#include "openosc/application/menu_rows.hpp"
#include <strings.h>

namespace openosc {
namespace {
using Kind = ui::PropertyKind;
int16_t read(const ui::PropertyList &list, unsigned index, scpi::MenuRow &row) {
    row = {};
    switch (list.kind(index)) {
    case Kind::Choice: case Kind::Toggle: {
        row.kind = scpi::MenuRow::Kind::Choice;
        row.options = list.options(index);
        const unsigned option = list.option(index);
        row.value = int32_t(option);
        // A value off the list (a legacy one) says what it is.
        if (option < row.options) list.optionName(index, option, row.text, sizeof row.text);
        else list.value(index, row.text, sizeof row.text);
        return 0;
    }
    case Kind::Number: row.kind = scpi::MenuRow::Kind::Number; row.value = list.number(index); return 0;
    case Kind::Action: row.kind = scpi::MenuRow::Kind::Action; return 0;
    case Kind::Info: row.kind = scpi::MenuRow::Kind::Info; list.value(index, row.text, sizeof row.text); return 0;
    case Kind::Page: break; // Its own list: no row of this one.
    }
    return -221;
}
// A number the row's steps reach: within its range, or where the steps from it do not clamp it back.
bool reachable(ui::PropertyList &list, unsigned index, int32_t value) {
    list.setNumber(index, value);
    if (list.number(index) != value) return false;
    int32_t low, high;
    if (list.range(index, low, high)) return value >= low && value <= high;
    list.adjust(index, 1);
    const bool above = list.number(index) < value;
    list.setNumber(index, value);
    list.adjust(index, -1);
    const bool below = list.number(index) > value;
    list.setNumber(index, value);
    return !above && !below;
}
int16_t write(ui::PropertyList &list, unsigned index, const int32_t *value, MenuRows::Outcome &outcome) {
    const auto kind = list.kind(index);
    if (kind == Kind::Action) {
        if (value) return -108;
        outcome = MenuRows::Outcome::Action; return 0;
    }
    if (kind == Kind::Info || kind == Kind::Page) return -221;
    if (!value) return -109;
    if (kind == Kind::Number) {
        const int32_t before = list.number(index);
        if (*value == before) return 0;
        list.beginEdit(index);
        if (!reachable(list, index, *value)) { list.cancelEdit(index, before); return -222; }
        if (!list.edited(index, before)) return 0;
        outcome = MenuRows::Outcome::Changed; return 0;
    }
    if (*value < 0 || unsigned(*value) >= list.options(index)) return -222;
    if (unsigned(*value) == list.option(index)) return 0; // As the keys: the option in force commits nothing.
    if (!list.choose(index, unsigned(*value))) return -221; // Refused (the list's notice says why on the panel).
    outcome = MenuRows::Outcome::Changed; return 0;
}
} // namespace
const MenuRows::Token *MenuRows::find(const char *name, const Token *tokens, size_t count) {
    for (size_t i = 0; i < count; ++i) if (!strcasecmp(name, tokens[i].name)) return &tokens[i];
    return nullptr;
}
int16_t MenuRows::serve(ui::PropertyList &list, unsigned index, const MenuRequest &request, Outcome &outcome) {
    outcome = Outcome::None;
    if (index >= list.count()) return -221;
    switch (request.op) {
    case MenuRequest::Op::Read: return read(list, index, *request.row);
    case MenuRequest::Op::Option: {
        const auto kind = list.kind(index);
        if (kind != Kind::Choice && kind != Kind::Toggle) return -221; // Only a choice has options.
        *request.total = list.options(index);
        if (request.size) *request.text = 0;
        if (request.option < *request.total) list.optionName(index, request.option, request.text, request.size);
        return 0;
    }
    case MenuRequest::Op::Write: return write(list, index, request.value, outcome);
    }
    return -221;
}
} // namespace openosc
