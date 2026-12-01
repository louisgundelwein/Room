// Dump nets of the first cell's schematic view of a .room file: one line per term: net index, net name (hex), x, y (DBU)
#include "database.h"
#include <cstdio>
#include <iostream>
#include <iomanip>
static std::string hex(const std::string &s){ static const char*d="0123456789abcdef"; std::string o; for(unsigned char c: s){o+=d[c>>4];o+=d[c&15];} return o; }
int main(int argc, char **argv) {
    const room::Database db = room::Database::loadFromFile(argv[1]);
    for (const auto &cell : db.lib().cells()) {
        const auto *content = cell.findContent(room::ViewType::Schematic);
        if (!content) continue;
        std::size_t i = 0;
        for (const auto &net : content->block().nets()) {
            for (const auto &t : net.terms()) std::cout << i << '\t' << hex(net.name()) << '\t' << t.position().x << '\t' << t.position().y << '\n';
            if (net.terms().empty()) std::cout << i << '\t' << hex(net.name()) << "\t-\t-\n";
            ++i;
        }
        break;
    }
}
