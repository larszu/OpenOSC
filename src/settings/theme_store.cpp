#include "openosc/settings/theme_store.hpp"
#include "openosc/i18n/text.hpp"
#include "openosc/storage/directories.hpp"
#include "openosc/storage/layout.hpp"
#include "openosc/settings/theme_json.hpp"
#include "openosc/settings/json_workspace.hpp"
#include "openosc/storage/json_files.hpp"
#include "openosc/storage/json_profile.hpp"
#include <cstring>

namespace openosc {
// theme.json, else theme.previous.json (a power loss between JsonFiles::write's two renames), as
// the calibration files (JsonProfile). Invalid files are archived; a read error in the JSON or an
// icon stops before anything is archived or written. A restored previous theme is written back as
// theme.json; with neither valid, the defaults are.
bool ThemeStore::load(bool visualResources, bool repair) {
    if (!repair) repairBeforeSave_ = true;
    // A busy workspace is unreadable now: the theme in force, the file and its names stay.
    if (!JsonWorkspace::idle()) { error_ = TextId::MsgCannotReadThemeJson; repaired_ = restored_ = false; return false; }
    error_ = TextId::Count; repaired_ = restored_ = false;
    if (!fs_.mounted()) { error_ = TextId::CsvStorageNotAvailable; return false; }
    char previous[JsonFiles::PathBytes];
    if (!JsonFiles::previousPath(storage::Layout::ThemeFile, previous, sizeof previous)) { error_ = TextId::MsgCannotReadThemeJson; return false; }
    JsonWorkspace::ThemeLease slot(JsonWorkspace::ThemeSlot::Store); // Off the stack (JsonWorkspace).
    if (!slot) { error_ = TextId::MsgCannotReadThemeJson; return false; }
    Theme &candidate = slot.make([] { return Theme{}; });
    bool resourceError = false;
    using Load = JsonProfile::Load;
    using Verdict = JsonProfile::Verdict;
    Load load;
    {   // The text is held only while the file is read: a restoring write() takes it again.
        JsonWorkspace::Text text;
        if (!text) { error_ = TextId::MsgCannotReadThemeJson; return false; }
        load = JsonProfile::load(storage::Layout::ThemeFile, previous, text.data(), text.capacity(), repaired_,
            [&](const char *json, size_t bytes) {
                if (!ThemeParser::parse(json, bytes, candidate)) return Verdict::Invalid;
                if (!visualResources) return Verdict::Valid;
                const auto assets = resources(candidate);
                resourceError = assets == ResourceState::StorageError;
                return assets == ResourceState::Valid ? Verdict::Valid : resourceError ? Verdict::StorageError : Verdict::Invalid;
            }, repair);
    }
    switch (load) {
    case Load::Current: theme_ = candidate; repairBeforeSave_ = false; return true;
    case Load::Previous:
        theme_ = candidate;
        if (repair) {
            restored_ = true;
            repairBeforeSave_ = !write(candidate);
            if (repairBeforeSave_) error_ = TextId::MsgThemeRestoredCannotWriteThemeJson; // In use even so.
        }
        return true;
    case Load::StorageError: error_ = resourceError ? TextId::MsgCannotReadThemeResources : TextId::MsgCannotReadThemeJson; return false;
    case Load::ArchiveError: error_ = TextId::MsgCannotPreserveInvalidTheme; return false;
    case Load::Missing: case Load::Repaired: break;
    }
    slot.make([] { return Theme::defaults(); });
    if (visualResources && !write(candidate)) { error_ = TextId::MsgCannotCreateDefaultThemeJson; return false; }
    theme_ = candidate;
    repairBeforeSave_ = !repair;
    return true;
}
bool ThemeStore::write(const Theme &theme) {
    JsonWorkspace::Text text;
    if (!text) return false;
    const size_t length = ThemeJson::encode(theme, text.data(), text.capacity());
    return length && storage::ensureDirectory(storage::Layout::Ui) == FR_OK && JsonFiles::write(storage::Layout::ThemeFile, text.data(), length);
}
ThemeStore::ResourceState ThemeStore::resources(const Theme& theme) {
    for (const auto& screen : theme.elements) {
        const auto& icon = screen[unsigned(ElementId::Icon)];
        if (!icon.visible) continue;
        if (!icon.icon[0]) return ResourceState::Invalid;
        const size_t length = std::strlen(icon.icon);
        if (length < 4 || std::strcmp(icon.icon + length - 4, ".bmp")) return ResourceState::Invalid;
        FIL file{};
        const auto opened = f_open(&file, icon.icon, FA_READ);
        if (opened == FR_NO_FILE || opened == FR_NO_PATH) return ResourceState::Invalid;
        if (opened != FR_OK) return ResourceState::StorageError;
        uint8_t header[54]; UINT count = 0;
        const bool sizeValid = f_size(&file) >= sizeof header && f_size(&file) <= 32768;
        const auto read = sizeValid ? f_read(&file, header, sizeof header, &count) : FR_OK;
        const FRESULT closed = f_close(&file);
        if (read != FR_OK || closed != FR_OK) return ResourceState::StorageError;
        if (!sizeValid || count != sizeof header || header[0] != 'B' || header[1] != 'M') return ResourceState::Invalid;
        int32_t width, height;
        std::memcpy(&width, header + 18, 4); std::memcpy(&height, header + 22, 4);
        // LVGL's BMP stream decoder expects bottom-up images.
        if (width < 1 || width > 64 || height < 1 || height > 64
            || (header[28] != 16 && header[28] != 24 && header[28] != 32)) return ResourceState::Invalid;
    }
    return ResourceState::Valid;
}
}
