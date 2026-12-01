// Review findings on the Xschem net PRs, each as Xschem's netlister decides it. Expected to fail
// until fixed. Arguments: fixture library folder, scratch folder.

#include "database.h"
#include "xschem_importer.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path g_scratch;
std::vector<std::string> g_library;
int failures = 0;

struct Result {
    std::vector<std::pair<std::string, std::set<std::pair<long, long>>>> nets; // name, term points (editor units)
    std::string error;
};

Result convert(const std::string &file, const std::string &body, std::optional<std::vector<std::string>> libraryPath)
{
    const fs::path path = g_scratch / file;
    std::ofstream(path) << "v {xschem version=3.4.5 file_version=1.2}\n" << body;
    room::XschemImporter::Options options;
    options.libraryPath = std::move(libraryPath);
    room::XschemImporter importer(options);
    const room::Database db = importer.importFile(path.string());
    Result result;
    if (!importer.errors().empty()) {
        result.error = importer.errors().front();
        return result;
    }
    for (const auto &net : db.lib().cells().at(0).findContent(room::ViewType::Schematic)->block().nets()) {
        std::set<std::pair<long, long>> points;
        for (const auto &t : net.terms()) points.insert({t.position().x / 1000, t.position().y / 1000});
        result.nets.push_back({net.name(), points});
    }
    return result;
}

// Names of the ROOM nets with a term at (x, y).
std::set<std::string> namesAt(const Result &r, long x, long y)
{
    std::set<std::string> names;
    for (const auto &[name, points] : r.nets)
        if (points.count({x, y})) names.insert(name);
    return names;
}

void check(const std::string &label, bool ok)
{
    std::cout << (ok ? "PASS " : "FAIL ") << label << '\n';
    if (!ok) ++failures;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    g_library = {argv[1]};
    g_scratch = argv[2];
    fs::create_directories(g_scratch);

    // Without a library path the converter must behave as before: nets join at shared wire ends only.
    const Result plain = convert("t_junction.sch", "N 0 0 0 100 {}\nN 0 50 100 50 {}\n", std::nullopt);
    check("no library path: a T junction stays two nets, as before", plain.error.empty() && plain.nets.size() == 2);

    // A spice_ignore wire connects nothing (netlist.c skip_wire): R1 stays on A, R2 on B.
    const Result ignored = convert("ignored_wire.sch",
                                   "C {devices/lab_pin.sym} 0 0 0 0 {name=l1 lab=A}\n"
                                   "C {devices/lab_pin.sym} 200 0 0 0 {name=l2 lab=B}\n"
                                   "C {devices/res.sym} 0 60 0 0 {name=R1}\n"
                                   "C {devices/res.sym} 200 60 0 0 {name=R2}\n"
                                   "N 0 0 0 30 {}\nN 200 0 200 30 {}\nN 0 0 200 0 {spice_ignore=true}\n",
                                   g_library);
    check("spice_ignore wire: R1 on A", ignored.error.empty() && namesAt(ignored, 0, 30) == std::set<std::string>{"A"});
    check("spice_ignore wire: R2 on B", ignored.error.empty() && namesAt(ignored, 200, 30) == std::set<std::string>{"B"});

    // Two labels with different names on one wired net: Xschem's netlister reports "Net shorted: A - B".
    const Result shorted = convert("label_short.sch",
                                   "C {devices/lab_pin.sym} 0 0 0 0 {name=l1 lab=A}\n"
                                   "C {devices/lab_pin.sym} 100 0 0 0 {name=l2 lab=B}\n"
                                   "N 0 0 100 0 {}\n",
                                   g_library);
    check("two labels on one wired net are refused as a short", !shorted.error.empty());

    // Stale made-up wire labs: Xschem names the two separate nets #net1 and #net2; ROOM must not give
    // both nets the same name (same name = same net for name-based readers).
    const Result stale = convert("stale_labels.sch",
                                 "C {devices/res.sym} 0 60 0 0 {name=R1}\n"
                                 "C {devices/res.sym} 200 60 0 0 {name=R2}\n"
                                 "N 0 0 0 30 {lab=#net1}\nN 200 0 200 30 {lab=#net1}\n",
                                 g_library);
    const auto a = namesAt(stale, 0, 30), b = namesAt(stale, 200, 30);
    check("separate nets with stale #net labs get different names", stale.error.empty() && a.size() == 1 && b.size() == 1 && a != b);

    return failures == 0 ? 0 : 1;
}
