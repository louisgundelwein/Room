// Object ids: assignment, lookup, duplicate rejection and survival through both codecs.
#include "block.h"
#include "compact_codec.h"
#include "database.h"
#include "object_ids.h"
#include "room_json_io.h"
#include "serialization.h"

#include <capnp/message.h>
#include <capnp/serialize.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

void require(bool value, const std::string &message)
{
    if (!value) {
        throw std::runtime_error(message);
    }
}

void requireThrows(const std::function<void()> &fn, const std::string &needle, const std::string &label)
{
    try {
        fn();
    } catch (const std::exception &e) {
        require(std::string(e.what()).find(needle) != std::string::npos,
                label + ": unexpected error: " + e.what());
        return;
    }
    throw std::runtime_error(label + ": no error");
}

std::string fileBytes(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

constexpr std::uint32_t kArcLayer = 5;

room::Shape withId(room::Shape shape, std::uint64_t id)
{
    shape.setId(id);
    return shape;
}

room::Shape rect(std::uint32_t layer, std::int64_t x, std::int64_t y, std::uint64_t id, std::int64_t width = 100,
                 std::int64_t height = 200)
{
    room::Shape::RectData data;
    data.layerId = layer;
    data.box = room::Box{x, y, x + width, y + height};
    return withId(room::Shape(data), id);
}

// Every optimizer path of the compact writer: rect array, rect group, polygon and
// path repeats, plain shapes, texts and arcs.
room::Block mixedBlock()
{
    room::Block block;
    std::uint64_t id = 100;
    // 2x2 grid of equal rectangles, listed out of grid order: becomes one rect array.
    for (auto [x, y] : {std::pair{500, 300}, {0, 0}, {0, 300}, {500, 0}}) {
        block.shapes().push_back(rect(1, x, y, id++));
    }
    // Two equal rectangles of another size: becomes a rect group.
    block.shapes().push_back(rect(1, 5000, 0, id++, 150));
    block.shapes().push_back(rect(1, 7000, 0, id++, 150));
    block.shapes().push_back(rect(1, 9000, 9000, id++, 100, 207));
    for (int i = 0; i < 2; ++i) {
        room::Shape::PolygonData polygon;
        polygon.layerId = 2;
        polygon.points = {{0, 0}, {10, 5}, {0, 10}}; // Exact duplicates become one repeat.
        block.shapes().push_back(withId(room::Shape(polygon), id++));
    }
    room::Shape::PolygonData single;
    single.layerId = 2;
    single.points = {{0, 0}, {40, 0}, {40, 40}, {0, 40}};
    block.shapes().push_back(withId(room::Shape(single), id++));
    for (int i = 0; i < 2; ++i) {
        room::Shape::PathData path;
        path.layerId = 3;
        path.width = 10;
        path.points = {{0, 100}, {500, 100}};
        block.shapes().push_back(withId(room::Shape(path), id++));
    }
    room::Shape::PathData lonePath;
    lonePath.layerId = 3;
    lonePath.width = 20;
    lonePath.points = {{0, 0}, {0, 900}, {900, 900}};
    block.shapes().push_back(withId(room::Shape(lonePath), id++));
    room::Shape::TextData text;
    text.layerId = 3;
    text.text = "label";
    text.position = {7, 8};
    block.shapes().push_back(withId(room::Shape(text), id++));
    room::Shape::ArcData arc;
    arc.layerId = kArcLayer;
    arc.center = {0, 0};
    arc.radius = 1.0;
    arc.endAngle = 90.0;
    block.shapes().push_back(withId(room::Shape(arc), id++));
    // Unassigned shapes mixed in keep id 0.
    block.shapes().push_back(rect(4, 0, 0, 0));
    return block;
}

// Geometry summary that is stable when compact storage reorders shapes. Properties are left
// out: compact storage can shift them between shapes of a layer that also holds texts.
// Compact storage turns arcs into paths, so the arc layer holds nothing else.
std::string describe(const room::Shape &shape)
{
    std::ostringstream out;
    if (const auto *r = shape.rect()) {
        out << "rect " << r->layerId << ' ' << r->box.llx << ' ' << r->box.lly << ' ' << r->box.urx << ' '
            << r->box.ury;
    } else if (const auto *p = shape.polygon()) {
        out << "polygon " << p->layerId;
        for (const auto &pt : p->points) {
            out << ' ' << pt.x << ',' << pt.y;
        }
    } else if (const auto *p = shape.path()) {
        if (p->layerId == kArcLayer) {
            return "arc";
        }
        out << "path " << p->layerId;
        for (const auto &pt : p->points) {
            out << ' ' << pt.x << ',' << pt.y;
        }
    } else if (const auto *t = shape.text()) {
        out << "text " << t->layerId << ' ' << t->text;
    } else if (shape.arc()) {
        return "arc";
    }
    return out.str();
}

std::map<std::uint64_t, std::string> shapesById(const room::Block &block)
{
    std::map<std::uint64_t, std::string> result;
    for (const auto &shape : block.shapes()) {
        if (shape.id() != 0) {
            require(result.emplace(shape.id(), describe(shape)).second, "Duplicate id after read");
        }
    }
    return result;
}

void assignFindValidate()
{
    room::Block block;
    block.shapes().push_back(rect(1, 0, 0, 0));
    block.shapes().push_back(rect(1, 0, 0, 10));
    block.instances().emplace_back("cell", room::Transform{});
    block.nets().emplace_back("n", room::SigType::Signal);
    require(room::assignMissingObjectIds(block) == 3, "Expected three assigned ids");
    require(block.shapes()[0].id() == 11 && block.shapes()[1].id() == 10, "Shape ids not max + 1");
    require(block.instances()[0].id() == 12 && block.nets()[0].id() == 13, "Instance/net ids not in traversal order");
    require(room::assignMissingObjectIds(block) == 0, "Assignment is not idempotent");
    require(block.highestId() == 13, "Highest id not recorded");
    room::Block afterDelete;
    afterDelete.setHighestId(13);
    afterDelete.instances().emplace_back("cell", room::Transform{});
    room::assignMissingObjectIds(afterDelete);
    require(afterDelete.instances()[0].id() == 14 && afterDelete.highestId() == 14, "Id of a deleted object given out again");
    const auto net = room::findObjectById(block, 13);
    require(net && net->kind == room::ObjectKind::Net && net->index == 0, "Net lookup failed");
    const auto shape = room::findObjectById(block, 10);
    require(shape && shape->kind == room::ObjectKind::Shape && shape->index == 1, "Shape lookup failed");
    require(!room::findObjectById(block, 0) && !room::findObjectById(block, 99), "Lookup invented an object");

    block.nets()[0].setId(10);
    requireThrows([&] { room::validateObjectIds(block); }, "Duplicate object id 10", "validate");
    requireThrows([&] { room::assignMissingObjectIds(block); }, "Duplicate object id 10", "assign");
    std::cout << "PASS assign above the highest id ever given in traversal order, find by id, duplicates rejected\n";
}

void compactCodec()
{
    const auto block = mixedBlock();
    capnp::MallocMessageBuilder message;
    room::writeCompactBlock(message.initRoot<room::schema::CompactBlock>(), block);
    const auto reader = message.getRoot<room::schema::CompactBlock>().asReader();
    // Layers 1..5 are stored at indices 0..4.
    require(reader.getLayerShapes()[0].getRectArrays().size() == 1 && reader.getLayerShapes()[0].getRectGroups().size() == 1,
            "Fixture no longer exercises rect arrays and groups");
    require(reader.getLayerShapes()[1].getPolygonRepeats().size() == 1 && reader.getLayerShapes()[2].getPathRepeats().size() == 1,
            "Fixture no longer exercises polygon and path repeats");
    require(!reader.getLayerShapes()[3].hasShapeIds(), "Layer without ids wrote an id list");
    const auto read = room::readCompactBlock(reader);
    require(read.shapes().size() == block.shapes().size(), "Shape count changed");
    require(shapesById(read) == shapesById(block), "Compact ids do not follow their shapes");

    auto layer = message.getRoot<room::schema::CompactBlock>().getLayerShapes()[0];
    layer.initShapeIds(layer.getShapeIds().size() - 1);
    requireThrows([&] { room::readCompactBlock(message.getRoot<room::schema::CompactBlock>().asReader()); },
                  "more shapes than shape ids", "short id list");
    std::cout << "PASS compact ids follow their shapes through arrays, groups and repeats; a short id list is refused\n";
}

// Rectangles on repeated positions are not taken for a grid, so each keeps its own id.
void repeatedPositions()
{
    room::Block block;
    std::uint64_t id = 1;
    for (auto [x, y] : {std::pair{0, 0}, {0, 0}, {500, 0}, {500, 300}}) {
        block.shapes().push_back(rect(1, x, y, id++));
    }
    capnp::MallocMessageBuilder message;
    room::writeCompactBlock(message.initRoot<room::schema::CompactBlock>(), block);
    const auto read = room::readCompactBlock(message.getRoot<room::schema::CompactBlock>().asReader());
    std::multiset<std::string> before, after;
    for (const auto &shape : block.shapes()) before.insert(describe(shape) + " #" + std::to_string(shape.id()));
    for (const auto &shape : read.shapes()) after.insert(describe(shape) + " #" + std::to_string(shape.id()));
    require(before == after, "Rectangles on repeated positions changed");
    std::cout << "PASS rectangles on repeated positions keep geometry and ids\n";
}

// One id cannot name every shape a shape with repetitions decodes into, so writing refuses it.
void repetitionRefused()
{
    room::Block block;
    room::Shape::RectData data;
    data.layerId = 1;
    data.box = room::Box{0, 0, 10, 10};
    data.columns = 2;
    data.rows = 2;
    data.stepX = 20;
    data.stepY = 20;
    block.shapes().push_back(withId(room::Shape(data), 5));
    capnp::MallocMessageBuilder message;
    requireThrows([&] { room::writeCompactBlock(message.initRoot<room::schema::CompactBlock>(), block); },
                  "has repetitions", "id on a shape with repetitions");
    std::cout << "PASS an id on a shape with repetitions is refused\n";
}

// A file whose ids repeat is refused on read (verbose and compact).
void duplicateOnRead()
{
    room::Block block;
    block.shapes().push_back(rect(1, 0, 0, 1));
    block.nets().emplace_back("n", room::SigType::Signal);
    block.nets().back().setId(2);
    capnp::MallocMessageBuilder message;
    room::writeCompactBlock(message.initRoot<room::schema::CompactBlock>(), block);
    message.getRoot<room::schema::CompactBlock>().getNets()[0].setId(1);
    requireThrows([&] { room::readCompactBlock(message.getRoot<room::schema::CompactBlock>().asReader()); },
                  "Duplicate object id 1", "duplicate in a compact block");
    std::cout << "PASS a compact block whose ids repeat is refused on read\n";
}

void databaseRoundTrip(const std::filesystem::path &dir)
{
    for (bool compact : {false, true}) {
        room::Database db;
        auto &view = db.lib().getOrCreateCell("top").getOrCreateContent(room::ViewType::Layout);
        view.block() = mixedBlock();
        view.block().instances().emplace_back("child", room::Transform{});
        view.block().instances().back().setArray(2, 3, 1000, 2000);
        view.block().instances().back().setId(7);
        view.block().nets().emplace_back("vdd", room::SigType::Power);
        view.block().nets().back().setId(8);
        const auto path = (dir / (compact ? "ids-compact.room" : "ids.room")).string();
        db.saveToFile(path, room::ViewType::Layout, {compact});
        const auto loaded = room::Database::loadFromFile(path);
        const auto &block = loaded.lib().cells()[0].contents()[0].block();
        require(shapesById(block) == shapesById(view.block()), "Shape ids lost on save/reopen");
        require(block.instances()[0].id() == 7 && block.nets()[0].id() == 8, "Instance or net id lost on save/reopen");
        view.block().setHighestId(50);
        db.saveToFile(path, room::ViewType::Layout, {compact});
        require(room::Database::loadFromFile(path).lib().cells()[0].contents()[0].block().highestId() == 50,
                "Highest id lost on save/reopen");

        view.block().nets().back().setId(100);
        const std::string saved = fileBytes(path);
        requireThrows([&] { db.saveToFile(path, room::ViewType::Layout, {compact}); }, "Duplicate object id 100", "duplicate on save");
        require(fileBytes(path) == saved, "Refused save changed the file");
        std::cout << "PASS ids and the highest id survive save/reopen and duplicates fail the save (compact=" << compact << ")\n";
    }
}

// Review: room-json is the git-friendly on-disk format of schematic and symbol views
// (the Xschem bridge saves and loads it), so ids must survive it too.
void jsonRoundTrip(const std::filesystem::path &dir)
{
    room::Database db;
    auto &view = db.lib().getOrCreateCell("top").getOrCreateContent(room::ViewType::Schematic);
    view.block().shapes().push_back(rect(1, 0, 0, 0));
    view.block().instances().emplace_back("res", room::Transform{});
    view.block().nets().emplace_back("n1", room::SigType::Signal);
    view.block().setHighestId(9);
    room::assignMissingObjectIds(view.block());
    const auto path = (dir / "top.schematic.json").string();
    require(room::RoomJsonIo::exportToFile(db, "top", room::ViewType::Schematic, path).ok, "JSON export failed");
    room::Database back;
    require(room::RoomJsonIo::importFromFile(path, back).ok, "JSON import failed");
    const auto &block = back.lib().cells()[0].contents()[0].block();
    require(block.shapes()[0].id() == 10 && block.instances()[0].id() == 11 && block.nets()[0].id() == 12,
            "Ids lost through room-json");
    require(block.highestId() == 12, "Highest id lost through room-json");
    std::cout << "PASS ids survive room-json\n";
}

// Review: visitLayoutFile is a read path (the KLayout reader uses it); it must not report id 0
// for shapes that have an id in a compact file.
void visitorIds(const std::filesystem::path &dir)
{
    room::Database db;
    auto &view = db.lib().getOrCreateCell("top").getOrCreateContent(room::ViewType::Layout);
    view.block().shapes().push_back(rect(1, 0, 0, 3));
    const auto path = (dir / "visit-compact.room").string();
    db.saveToFile(path, room::ViewType::Layout);
    std::uint64_t visited = 0;
    room::LayoutVisitHandlers handlers;
    handlers.onShape = [&](const std::string &, room::Shape shape) { visited = shape.id(); };
    room::visitLayoutFile(path, handlers);
    require(visited == 3, "visitLayoutFile dropped the shape id of a compact view");
    std::cout << "PASS visitLayoutFile keeps compact shape ids\n";
}

} // namespace

int main(int argc, char **argv)
{
    try {
        require(argc == 2, "Usage: object_ids_unit output_dir");
        std::filesystem::create_directories(argv[1]);
        assignFindValidate();
        compactCodec();
        repeatedPositions();
        repetitionRefused();
        duplicateOnRead();
        databaseRoundTrip(argv[1]);
        jsonRoundTrip(argv[1]);
        visitorIds(argv[1]);
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL " << e.what() << '\n';
    }
    return 1;
}
