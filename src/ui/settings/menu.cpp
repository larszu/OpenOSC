#include "openosc/ui/settings/menu.hpp"
#include "openosc/i18n/utf8.hpp"
#include <cstring>

namespace openosc::ui {
void SettingsMenu::open() {
    page_ = SettingsPage::Root;
    for (auto &selected : selected_) selected = 0;
}
void SettingsMenu::open(SettingsPage page, SettingsAction action) {
    open();
    // Each parent's selection is the row that leads down, so Back returns along the same path.
    for (auto child = page; child != SettingsPage::Root && child < SettingsPage::Count;) {
        const auto parent = definition(child).parent;
        const auto &above = definition(parent);
        for (unsigned i = 0; i < above.count; ++i)
            if (above.entries[i].child == child) selected_[unsigned(parent)] = uint8_t(i);
        child = parent;
    }
    page_ = page < SettingsPage::Count ? page : SettingsPage::Root;
    for (unsigned i = 0; i < count(); ++i)
        if (entry(i).action == action) selected_[unsigned(page_)] = uint8_t(i);
}
bool SettingsMenu::back() {
    if (page_ == SettingsPage::Root) return false;
    page_ = definition().parent;
    return true;
}
SettingsAction SettingsMenu::enter(unsigned row) {
    select(row);
    const auto item = entry(row);
    if (item.child != SettingsPage::Count) page_ = item.child;
    return item.action;
}
unsigned SettingsMenu::path(char *output, size_t capacity, unsigned depth) const {
    TextId parts[unsigned(SettingsPage::Count) + 1];
    unsigned count = 0;
    for (auto page = page_; page != SettingsPage::Root && page < SettingsPage::Count && count < unsigned(SettingsPage::Count);) {
        const auto parent = definition(page).parent;
        const auto &above = definition(parent);
        TextId name = definition(page).title;
        for (unsigned i = 0; i < above.count; ++i) if (above.entries[i].child == page) name = above.entries[i].name;
        parts[count++] = name;
        page = parent;
    }
    parts[count++] = TextId::SettingsPath; // The root, outermost.
    const unsigned shown = depth < count ? depth : count;
    size_t used = 0;
    if (capacity) output[0] = 0;
    if (shown < count) utf8::append(output, capacity, used, "... / ", 6); // ASCII is available in every UI font.
    for (unsigned i = shown; i-- > 0;) {
        const char *part = tr(parts[i]);
        utf8::append(output, capacity, used, part, std::strlen(part));
        if (i) utf8::append(output, capacity, used, " / ", 3);
    }
    return shown;
}
const SettingsEntry &SettingsMenu::entry(unsigned row) const {
    static constexpr SettingsEntry empty{TextId::Count, SettingsAction::None};
    return row < count() ? definition().entries[row] : empty;
}
} // namespace openosc::ui
