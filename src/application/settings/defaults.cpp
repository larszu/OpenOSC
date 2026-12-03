#include "openosc/application/controller.hpp"
#include "openosc/i18n/text.hpp"

namespace openosc {
void ApplicationController::restoreSettings(uint32_t now) {
    if (shots_.busy()) { view_.notify(Tooltip::Unavailable, tr(TextId::MsgFinishScreenshotFirst),now); return; }
    Preferences defaults;
    defaults.theme = Preferences::ThemeMode::BuiltinDefaults; // Preserve the user's theme file.
    if (!preferences_.save(defaults)) { view_.notify(Tooltip::Critical, preferences_.error(),now); return; }
    prefs_=defaults; saves_.dropSettings(); saves_.dropTheme();
    confirmAction_=ShutdownAction::Restart;
    requestShutdown(now);
}
} // namespace openosc
