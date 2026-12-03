#include "openosc/settings/theme_store.hpp"
#include "openosc/i18n/text.hpp"

namespace openosc {
bool ThemeStore::savePlot(const plot::Options &options) {
    if (!options.valid()) {
        error_ = TextId::MsgInvalidDisplayOptions;
        return false;
    }
    if (!fs_.mounted()) {
        error_ = TextId::CsvStorageNotAvailable;
        return false;
    }
    if (repairBeforeSave_ && (!load(false, true) || repairBeforeSave_)) return false;
    // The options are written in place, the earlier ones kept to restore on failure: no copy of the
    // whole theme on the stack under the shutdown's saves (no instrument command runs during a write).
    const auto previous = theme_.plot;
    theme_.plot = options;
    theme_.plot.centerHeldTrigger = false;
    if (!write(theme_)) {
        theme_.plot = previous;
        error_ = TextId::MsgCannotSaveDisplayJson;
        return false;
    }
    error_ = TextId::Count;
    return true;
}
} // namespace openosc
