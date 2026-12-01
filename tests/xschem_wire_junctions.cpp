// ROOM nets from Xschem wires join where Xschem joins them: at shared endpoints and where a wire
// ends on another wire (T junction). Wires that only cross stay separate. An instance pin on a wire
// (as the editor stages it) is a term of that wire's net; on a crossing it joins nothing and goes to
// the net Xschem names first (labelled nets first, then the first wire). Pins that share a point on
// no wire are one net, named as Xschem's netlister named them (a label on the point names it).

#include "database.h"
#include "xschem_importer.h"
#include "xschem_io.h"

#include <iostream>
#include <set>
#include <string>

namespace {

// Net names of a schematic made of `wires`, one name per ROOM net.
std::multiset<std::string> netsOf(const std::string &wires)
{
    room::XschemImporter importer;
    const room::Database db = importer.importText("v {xschem version=3.4.5 file_version=1.2}\n" + wires, ".sch", "t");
    if (!importer.errors().empty()) throw std::runtime_error(importer.errors().front());
    std::multiset<std::string> names;
    for (const auto &net : db.lib().cells().at(0).findContent(room::ViewType::Schematic)->block().nets())
        names.insert(net.name());
    return names;
}

bool expect(const std::string &label, const std::string &wires, std::size_t count, const std::string &name = "")
{
    const auto names = netsOf(wires);
    if (names.size() != count || (!name.empty() && names.count(name) != 1)) {
        std::cerr << label << ": expected " << count << " net(s)" << (name.empty() ? "" : " incl. " + name) << ", got";
        for (const auto &n : names) std::cerr << ' ' << n;
        std::cerr << '\n';
        return false;
    }
    std::cout << "PASS " << label << '\n';
    return true;
}

using Terms = std::multiset<std::set<std::pair<long, long>>>;

// Nets of `wires` with instance `pins` (editor units).
std::vector<room::Net> netsWithPins(const std::vector<std::string> &wires, const std::vector<room::xschem::XschemPin> &pins)
{
    room::Cell cell("t");
    room::CellContent content(room::ViewType::Schematic);
    content.setDbuPerEditorUnit(1);
    std::vector<std::string> warnings;
    room::xschem::importRecords(wires, cell, content, warnings, pins);
    if (!warnings.empty()) throw std::runtime_error(warnings.front());
    return content.block().nets();
}

// Term points of each net of `wires` with instance `pins` (editor units).
Terms termsWithPins(const std::vector<std::string> &wires, const std::vector<room::xschem::XschemPin> &pins)
{
    Terms result;
    for (const auto &net : netsWithPins(wires, pins)) {
        std::set<std::pair<long, long>> points;
        for (const auto &t : net.terms()) points.insert({t.position().x, t.position().y});
        result.insert(points);
    }
    return result;
}

bool expectTerms(const std::string &label, const std::vector<std::string> &wires, const std::vector<room::xschem::XschemPin> &pins,
                 const Terms &expected)
{
    if (termsWithPins(wires, pins) == expected) {
        std::cout << "PASS " << label << '\n';
        return true;
    }
    std::cerr << label << ": unexpected nets\n";
    return false;
}

// The single net with a term at `at` must have `name`.
bool expectNamed(const std::string &label, const std::vector<std::string> &wires, const std::vector<room::xschem::XschemPin> &pins,
                 room::Point at, const std::string &name)
{
    std::vector<std::string> found;
    for (const auto &net : netsWithPins(wires, pins))
        for (const auto &t : net.terms()) if (t.position().x == at.x && t.position().y == at.y) found.push_back(net.name());
    if (found == std::vector<std::string>{name}) {
        std::cout << "PASS " << label << '\n';
        return true;
    }
    std::cerr << label << ": nets at the point:";
    for (const auto &n : found) std::cerr << ' ' << n;
    std::cerr << '\n';
    return false;
}

bool expectRefused(const std::string &label, const std::vector<std::string> &wires, const std::vector<room::xschem::XschemPin> &pins,
                   const std::vector<std::string> &mentions)
{
    try {
        netsWithPins(wires, pins);
        std::cerr << label << ": accepted\n";
        return false;
    } catch (const std::runtime_error &e) {
        const std::string what = e.what();
        for (const auto &m : mentions) if (what.find(m) == std::string::npos) {
            std::cerr << label << ": message lacks " << m << ": " << what << '\n';
            return false;
        }
    }
    std::cout << "PASS " << label << '\n';
    return true;
}

} // namespace

int main()
{
    bool ok = true;
    ok &= expect("T junction joins", "N 0 0 0 100 {}\nN 0 50 100 50 {}\n", 1);
    ok &= expect("T junction takes the label", "N 0 0 0 100 {lab=A}\nN 0 50 100 50 {}\nC {lab_pin.sym} 0 0 0 0 {name=p1 lab=A}\n", 1, "A");
    ok &= expect("T junction on a diagonal wire", "N 0 0 100 100 {}\nN 50 50 200 50 {}\n", 1);
    ok &= expect("chain of T junctions", "N 0 0 0 100 {}\nN 0 50 100 50 {}\nN 50 50 50 200 {}\nN 50 150 90 150 {}\n", 1);
    ok &= expect("crossing wires stay apart", "N 0 0 0 100 {}\nN -50 50 50 50 {}\n", 2);
    ok &= expect("wire ending past another stays apart", "N 0 0 0 100 {}\nN 10 50 100 50 {}\n", 2);
    ok &= expectTerms("pin on a wire's middle is a term of its net", {"N 0 0 100 0 {}"}, {{{50, 0}, 0, ""}}, {{{0, 0}, {50, 0}, {100, 0}}});
    ok &= expectTerms("pin on a diagonal wire's middle", {"N 0 0 100 100 {}"}, {{{50, 50}, 0, ""}}, {{{0, 0}, {50, 50}, {100, 100}}});
    ok &= expectTerms("pin where two wires cross joins neither: first wire's net", {"N 0 0 0 100 {}", "N -50 50 50 50 {}"}, {{{0, 50}, 0, ""}},
                      {{{0, 0}, {0, 100}, {0, 50}}, {{-50, 50}, {50, 50}}});
    ok &= expectTerms("pin where two wires cross: first wire of the net counts, not of the crossing",
                      {"N -50 50 -50 0 {}", "N 0 0 0 100 {}", "N -50 50 50 50 {}"}, {{{0, 50}, 0, ""}},
                      {{{0, 0}, {0, 100}}, {{-50, 0}, {-50, 50}, {50, 50}, {0, 50}}});
    ok &= expectTerms("pin where two wires cross: a labelled net before an unlabelled one",
                      {"N 0 0 0 100 {lab=#net1}", "N -50 50 50 50 {lab=VDD}"}, {{{0, 50}, 0, ""}},
                      {{{0, 0}, {0, 100}}, {{-50, 50}, {50, 50}, {0, 50}}});
    ok &= expectTerms("pin off every wire and pin on a wire end add nothing", {"N 0 0 100 0 {}"}, {{{50, 10}, 0, ""}, {{100, 0}, 1, ""}},
                      {{{0, 0}, {100, 0}}});
    // Pins Xschem connects without a wire (netlist.c name_attached_inst: other instances' pins on an
    // equal point). Pins are {point, instance, net}.
    const room::Point p{0, 30};
    ok &= expectNamed("label on a device pin, no wire: one net named by the label", {}, {{p, 0, "GND"}, {p, 1, "GND"}}, p, "GND");
    ok &= expectTerms("two device pins touching, no wire: one net", {}, {{p, 0, "#net3"}, {p, 1, "#net3"}}, {{{0, 30}}});
    ok &= expectNamed("two device pins touching keep Xschem's made-up name", {}, {{p, 0, "#net3"}, {p, 1, "#net3"}}, p, "#net3");
    ok &= expectTerms("several pins and a label on one point: one net, one term", {"N 100 0 200 0 {lab=A}"},
                      {{p, 0, "GND"}, {p, 1, "GND"}, {p, 2, "GND"}, {p, 3, "GND"}}, {{{0, 30}}, {{100, 0}, {200, 0}}});
    ok &= expectTerms("a label on a pin at a wire end adds no second net", {"N 0 30 100 30 {lab=GND}"}, {{p, 0, "GND"}, {p, 1, "GND"}},
                      {{{0, 30}, {100, 30}}});
    ok &= expectTerms("a lone pin, or pins the netlister skipped (no name), make no net", {},
                      {{p, 0, "GND"}, {{0, 90}, 1, ""}, {{0, 90}, 2, ""}}, {});
    ok &= expectTerms("pins of one instance on one point make no net, also with two names", {},
                      {{p, 0, "DRV"}, {p, 0, "IN"}, {{0, 90}, 1, "#net1"}, {{0, 90}, 1, "#net1"}}, {});
    ok &= expectRefused("two labels on one pin, no wire: a short between named nets is refused", {},
                        {{p, 0, "GND"}, {p, 1, "GND"}, {p, 2, "VDD"}}, {"(0, 30)", "GND", "VDD", "short Xschem also reports"});
    ok &= expectRefused("a second pin of one instance on another instance's net is a short", {},
                        {{p, 0, "#net1"}, {p, 1, "#net1"}, {p, 0, "#net2"}}, {"(0, 30)", "#net1", "#net2"});
    return ok ? 0 : 1;
}
