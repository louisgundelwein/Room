#include "object_ids.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace room {
namespace {

// Calls visit(kind, index, id) for every object in assignment order.
template <typename BlockType, typename Visit>
void forEachObject(BlockType &block, Visit &&visit)
{
    for (std::size_t i = 0; i < block.shapes().size(); ++i) {
        visit(ObjectKind::Shape, i, block.shapes()[i]);
    }
    for (std::size_t i = 0; i < block.instances().size(); ++i) {
        visit(ObjectKind::Instance, i, block.instances()[i]);
    }
    for (std::size_t i = 0; i < block.nets().size(); ++i) {
        visit(ObjectKind::Net, i, block.nets()[i]);
    }
}

const char *kindName(ObjectKind kind)
{
    switch (kind) {
    case ObjectKind::Shape: return "shape";
    case ObjectKind::Instance: return "instance";
    case ObjectKind::Net: return "net";
    }
    return "object";
}

template <typename Data>
bool repeats(const Data &data)
{
    return data.copies.size() > 1 || data.columns > 1 || data.rows > 1;
}

// True when the shape stands for several placed shapes (array or copy list).
bool hasRepetitions(const Shape &shape)
{
    switch (shape.type()) {
    case Shape::Type::Rect: return repeats(*shape.rect());
    case Shape::Type::Polygon: return repeats(*shape.polygon());
    case Shape::Type::Path: return repeats(*shape.path());
    case Shape::Type::Text:
    case Shape::Type::Arc: return false;
    }
    return false;
}

} // namespace

void validateObjectIds(const Block &block)
{
    std::unordered_map<std::uint64_t, ObjectRef> seen;
    std::uint64_t largest = 0;
    forEachObject(block, [&](ObjectKind kind, std::size_t index, const auto &object) {
        if (object.id() == 0) {
            return;
        }
        largest = std::max(largest, object.id());
        const auto [it, inserted] = seen.emplace(object.id(), ObjectRef{kind, index});
        if (!inserted) {
            throw std::runtime_error("Duplicate object id " + std::to_string(object.id()) + ": " +
                                     kindName(it->second.kind) + " " + std::to_string(it->second.index) + " and " +
                                     kindName(kind) + " " + std::to_string(index));
        }
    });
    for (std::size_t i = 0; i < block.shapes().size(); ++i) {
        const Shape &shape = block.shapes()[i];
        if (shape.id() != 0 && hasRepetitions(shape)) {
            throw std::runtime_error("Shape " + std::to_string(i) + " with id " + std::to_string(shape.id()) +
                                     " has repetitions; one id cannot name several placed shapes");
        }
    }
    if (block.highestId() != 0 && block.highestId() < largest) {
        throw std::runtime_error("Highest id " + std::to_string(block.highestId()) + " is below object id " +
                                 std::to_string(largest));
    }
}

std::size_t assignMissingObjectIds(Block &block)
{
    validateObjectIds(block);
    std::uint64_t next = block.highestId();
    forEachObject(block, [&](ObjectKind, std::size_t, const auto &object) { next = std::max(next, object.id()); });
    std::size_t assigned = 0;
    forEachObject(block, [&](ObjectKind, std::size_t, auto &object) {
        if (object.id() != 0) {
            return;
        }
        if (next == std::numeric_limits<std::uint64_t>::max()) {
            throw std::runtime_error("Object ids exhausted");
        }
        object.setId(++next);
        ++assigned;
    });
    block.setHighestId(next);
    return assigned;
}

std::optional<ObjectRef> findObjectById(const Block &block, std::uint64_t id)
{
    std::optional<ObjectRef> found;
    if (id == 0) {
        return found;
    }
    forEachObject(block, [&](ObjectKind kind, std::size_t index, const auto &object) {
        if (!found && object.id() == id) {
            found = ObjectRef{kind, index};
        }
    });
    return found;
}

} // namespace room
