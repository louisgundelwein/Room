#pragma once



#include "block.h"

#include "cell.h"

#include "cell_content.h"

#include "source_info.h"



#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <vector>



namespace room::xschem {



std::vector<std::string> readRecords(const std::string &path, std::vector<std::string> &errors);
std::vector<std::string> readRecordsFromText(const std::string &text, std::vector<std::string> &errors);

// One Xschem record split into its fields: coordinates in Xschem units, the symbol reference (C)
// or text (T) and the attributes still escaped and without their braces. `id` is the ROOM shape or
// instance the record came from (collectRecords); 0 for header and synthesized records.
struct Record {
    char kind = 0;
    int layer = 0, rotation = 0, flip = 0;
    std::vector<double> values;
    std::string text, attributes;
    std::uint64_t id = 0;
};
// Throws on a record that is not complete.
Record parseRecord(const std::string &record);

// Remove the backslash escapes of an Xschem string (load_ascii_string).
std::string decodeString(const std::string &value);
// Add the backslash escapes decodeString removes (before \\, { and }).
std::string encodeString(const std::string &value);

// Attributes of an Xschem record (Record::attributes: escaped, no enclosing braces).
std::vector<Property> parseAttributes(const std::string &encoded);

// An instance pin as Xschem's netlister sees it: where it connects (DBU), the instance it belongs to
// (file order) and the net the netlister gives it (empty when it skips the pin).
struct XschemPin {
    Point at;
    std::size_t instance = 0;
    std::string net;
};

class XschemSymbols;
// What Xschem's netlister (netlist.c, top level, SPICE mode, lvs_ignore off) gives a schematic's
// records: every instance pin with its net, and per wire record the lab a save in Xschem writes:
// the netlister's name, except that a wire keeps its own lab when both are made up (#netN or none)
// or the netlister skips it. Pins are placed from each instance's symbol with its rotation and
// flip. Throws, naming instance and symbol, when a symbol is not found or is a Tcl expression or
// generator (only Xschem can evaluate those).
struct XschemNets {
    std::vector<XschemPin> pins;
    std::vector<std::string> wireLabels;
};
XschemNets schematicNets(const std::vector<std::string> &records, XschemSymbols &symbols, double dbuPerEditorUnit);

// Converts Xschem records into `content`. Nets follow Xschem's wire rule (joined at shared ends and
// where a wire ends on another; crossings stay apart). `pins` on a wire become terms of its net.
// Named pins of two or more instances on one point and no wire are one net with a term there (two
// names there are a short: refused). `wireLabels`, when given, replace the wire records' lab (one
// per N record).
void importRecords(const std::vector<std::string> &records, Cell &cell, CellContent &content,
                   std::vector<std::string> &warnings, const std::vector<XschemPin> &pins = {},
                   const std::vector<std::string> &wireLabels = {});

void exportRecords(std::ostream &out, const Cell &cell, const CellContent &content);

// The records a native Xschem editor shows for `content`, each with the id of its shape or
// instance. They are exportRecords' records, except that a view from Xschem (source format
// "xschem") skips the Qucs conversions: no primitive canonicalization, no label propagation,
// and instances keep their stored attributes (without the importer's core.primitive and
// editor.* / xschem.native.* fields). Both honour the exact Xschem fields a native save stores
// as xschem.native.* properties.
std::vector<Record> collectRecords(const Cell &cell, const CellContent &content);
// One record as an Xschem file line (numbers with 12 significant digits).
void formatRecord(std::ostream &out, const Record &record);

// Normalize instances written by Qucs ROOM save so Xschem can resolve symbols.
void annotateInstanceForStorage(Instance &inst);
void annotateBlockForStorage(Block &block);

// Build Xschem graph B-record from Qucs diagram properties when available.
std::optional<std::string> graphRecordForContent(const Block &block, const CellContent &content);

// Convert Xschem graph B-record to Qucs <Diagrams> lines (ngspice probe names).
std::vector<std::string> graphRecordToDiagramLines(const std::string &graphRecord, const Block &block);

enum class GraphSyncDirection {
    FromQucsDiagram,  // Qucs save/import: diagrams geometry is authoritative
    FromXschemGraph,  // Xschem save/import: graph geometry is authoritative
    DeriveMissing,    // Export/open: only create the missing representation
};

// Keep section.graph (Xschem) and section.Diagrams (Qucs) in sync for dual-tool cells.
void syncDualToolGraphProperties(Block &block, CellContent &content,
                                 GraphSyncDirection direction = GraphSyncDirection::DeriveMissing);

bool isValidGraphRecord(const std::string &record);
void replaceSectionLines(std::vector<Property> &props, const std::string &name, const std::vector<std::string> &lines);
void copyAllSectionLinesIfMissing(std::vector<Property> &dest, const std::vector<Property> &src,
                                  const std::string &name);
void removeInvalidGraphProperties(std::vector<Property> &props);

} // namespace room::xschem

