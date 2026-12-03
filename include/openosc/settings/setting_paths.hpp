#pragma once
#include "openosc/settings/preferences.hpp"
#include <cstddef>
#include <cstdint>

namespace openosc {
// The Settings pages' values by their settings.json paths ("display.battery", "scope.keys.f4_hold",
// "power_off_minutes"), for SYSTem:SET (GitHub #333). A value is the file's own JSON: 65, true, "volts".
// A write is checked as the file is at power-on (PreferencesJson::parse of the settings in force with
// that one value), read back as the file would save it, and kept only when it is one of the menu's
// own choices; the result differs from the settings in force in that setting alone. The text and the
// tree live in JsonWorkspace (never on the stack): while a file operation holds it, Busy.
class SettingPaths {
public:
    enum class Status : uint8_t {
        Ok,
        Unknown,     // No such setting (or, for keys(), no setting under that path).
        Unavailable, // A setting this board's menu does not show.
        Type,        // Not the setting's kind of value (a number, true/false, a quoted name).
        Range,       // A number the file or the menu does not take.
        Illegal,     // A name (or true/false) the file or the menu does not take.
        Busy,        // JsonWorkspace is in use.
    };
    struct Setting;
    static const Setting *find(const char *path);
    static const char *path(const Setting &setting);
    // Run mode, interleave and record memory: the capture restarts with the new value.
    static bool capture(const Setting &setting);
    static bool runMode(const Setting &setting); // Settings > Performance > Run mode (applySettings' committed row).
    // The value in force as the file has it (a key the file leaves out: what that means).
    static Status read(const Preferences &values, const Setting &setting, char *out, size_t size);
    // `current` with `value` (65, true/ON/1, "volts") in that setting; changes: it differs from current.
    static Status choose(const Preferences &current, const Setting &setting, const char *value, Preferences &chosen, bool &changes);
    // Both hold the same value of the setting (as the file has it).
    static bool same(const Preferences &a, const Preferences &b, const Setting &setting);
    // From `start`: the menu's choices of a setting as the file has them (true/false; none for a number
    // without fixed choices), or the quoted paths of the settings under a path ("" all, "display",
    // "scope.keys"). `out`: the items, comma-separated; `count` of `total` fit.
    static Status keys(const Preferences &values, const char *path, uint32_t start, char *out, size_t size,
                       uint32_t &count, uint32_t &total);
};
} // namespace openosc
