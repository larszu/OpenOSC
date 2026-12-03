#pragma once
#include "openosc/scpi/backend.hpp"
#include "openosc/ui/editors/property_list.hpp"
#include <cstddef>
#include <cstdint>

namespace openosc {
// What a host asks of one menu row (GitHub #333, Backend::menuRead/menuOption/menuWrite).
struct MenuRequest {
    enum class Op : uint8_t { Read, Option, Write };
    Op op = Op::Read;
    scpi::MenuRow *row = nullptr;                         // Read.
    unsigned option = 0, *total = nullptr;                // Option: its index, and how many there are.
    char *text = nullptr; size_t size = 0;                // Option: its name.
    const int32_t *value = nullptr;                       // Write: the option or number; null for an action row.
    scpi::Backend *writer = nullptr;
    bool *capture = nullptr;
    void releaseCapture() const {
        if (writer) { writer->releaseFrame(); *capture = true; }
    }
};
// A menu's row as a host sees it: read from its PropertyList and set through choose() and setNumber(),
// checked as the keys check it (an option of the list, a number its steps reach). The owner commits a
// Changed row through the panel's own apply path and runs an Action row as MENU would.
class MenuRows {
public:
    // A row's SCPI token and its row in the menu's own numbering (the owner maps it to an index shown).
    struct Token { const char *name; uint8_t row; };
    enum class Outcome : uint8_t { None, Changed, Action };
    static const Token *find(const char *name, const Token *tokens, size_t count);
    template <size_t N> static const Token *find(const char *name, const Token (&tokens)[N]) { return find(name, tokens, N); }
    // The request on row `index` of `list` (count() or above: not shown now, -221): 0 or the SCPI error.
    // A Write that changed the list is Changed; an action row asked to run is Action; nothing else changed.
    static int16_t serve(ui::PropertyList &list, unsigned index, const MenuRequest &request, Outcome &outcome);
};
} // namespace openosc
