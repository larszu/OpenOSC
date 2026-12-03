#include "openosc/scpi/engine.hpp"
#include <cstring>

namespace openosc::scpi {
namespace {
constexpr size_t PathBytes = 48;
const char *skip(const char *p) { while (*p == ' ') ++p; return p; }
// A quoted settings.json path ("display.battery", 'scope.keys'; "" for SET:KEYS? of every setting):
// lower-case letters, digits, '_' and '.'. p moves past it and the spaces after it. 0 or the SCPI error.
int16_t path(const char *&p, char *out, size_t size) {
    if (!*p) return -109;
    if (*p != '"' && *p != '\'') return -104;
    const char quote = *p++;
    size_t n = 0;
    for (; *p && *p != quote; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.') || n + 1 >= size) return -224;
        out[n++] = c;
    }
    if (*p != quote) return -104;
    out[n] = 0;
    p = skip(p + 1);
    return 0;
}
// The value after the path's comma: a quoted name whole, or the text up to a comma. 0 or the SCPI error.
int16_t value(const char *p, char *out, size_t size) {
    p = skip(p);
    const char *end;
    if (*p == '"' || *p == '\'') {
        end = std::strchr(p + 1, *p);
        if (!end) return -104;
        ++end;
    } else end = p + std::strcspn(p, ",");
    size_t n = size_t(end - p);
    while (n && p[n - 1] == ' ') --n;
    const char *rest = skip(end);
    if (*rest) return *rest == ',' ? -108 : -104;
    if (!n) return -109;
    if (n >= size) return -104;
    std::memcpy(out, p, n); out[n] = 0;
    return 0;
}
} // namespace
// SYSTem:SET "path",value, SYSTem:SET? "path" and SYSTem:SET:KEYS? "path"[,start] (GitHub #333): the
// Settings pages by their settings.json keys, values as the file has them; the backend checks and applies
// them as the menu does. A write that changes the capture let this session's kept record go first.
bool Engine::settingsCommand(const Command &c) {
    const bool keys = Header::matches(c.header, "SYSTem:SET:KEYS");
    if (!keys && !Header::matches(c.header, "SYSTem:SET")) return false;
    const char *p = c.argument;
    char name[PathBytes];
    if (keys && !c.query) { error(-108); return true; } // A query only.
    if (const int16_t e = path(p, name, sizeof name)) { error(e, c.query); return true; }
    if (keys) { // total,count then count items from start, as MMEM:CAT? pages.
        double start = 0;
        if (*p && (*p++ != ',' || !*skip(p) || std::strspn(p, " 0123456789") != std::strlen(p) || !Header::number(p, start) ||
                   start > 4294967295.0)) { error(-222, true); return true; }
        char list[ReplyBytes - 32];
        uint32_t count = 0, total = 0;
        if (const int16_t e = backend_.settingKeys(name, uint32_t(start), list, sizeof list, count, total)) { error(e, true); return true; }
        if (!count && start < total) errors_.push(-223); // An item longer than a reply: skip it with start + 1.
        reply("%lu,%lu%s%s", (unsigned long)total, (unsigned long)count, *list ? "," : "", list);
        return true;
    }
    if (c.query) {
        if (*p) { error(-108, true); return true; }
        char text[48];
        if (const int16_t e = backend_.settingRead(name, text, sizeof text)) error(e, true);
        else reply("%s", text);
        return true;
    }
    if (*p != ',') { error(*p ? -104 : -109); return true; }
    char text[48];
    if (const int16_t e = value(p + 1, text, sizeof text)) { error(e); return true; }
    bool capture = false;
    const int16_t e = backend_.settingWrite(name, text, capture);
    if (capture) preambleChannels_ = 0; // As apply(): the lease went before the change.
    if (e) error(e);
    return true;
}
} // namespace openosc::scpi
