#pragma once
#include "lvgl.h"
#include "openosc/i18n/text.hpp"

namespace openosc::ui {
// A text a component shows: a TextId (resolved in the language in force whenever it is drawn, with
// its shorter versions) or a text built at run time (a number, a file name, a formatted message).
struct TextRef {
    TextId id = TextId::Count;
    const char *raw = "";
    constexpr TextRef() = default;
    constexpr TextRef(TextId text) : id(text) {}
    constexpr TextRef(const char *text) : raw(text ? text : "") {}
    bool localized() const { return id != TextId::Count; }
    const char *text() const { return localized() ? tr(id) : raw; }
    bool empty() const { return !localized() && !raw[0]; }
};
// Up to three versions of one text, longest first: a TextId's Full, Short and Compact (each once),
// or a single text built at run time.
struct TextCandidates {
    static constexpr unsigned Capacity = 3;
    const char *text[Capacity]{};
    uint8_t variant[Capacity]{};
    unsigned count = 0;
    TextId id = TextId::Count; // For diagnostics; Count: a run-time text.
    static TextCandidates of(TextId id);
    static TextCandidates of(const char *text);
    static TextCandidates of(TextRef text) { return text.localized() ? of(text.id) : of(text.raw); }
};
// How a text may adapt (CONTRACT: docs/TRANSLATING.md#layout): the faces it may take, nominal
// first, then the smaller or condensed ones that stay readable; whether it may take several lines
// within the box; whether, as the last resort, it may end in an ellipsis (never for readings,
// units, warnings or settings: `critical`).
struct TextPolicy {
    static constexpr unsigned Capacity = 3;
    const lv_font_t *fonts[Capacity]{};
    unsigned fontCount = 0;
    bool wrap = false;
    bool ellipsis = false;
    bool critical = false;
    int letterSpace = 0, lineSpace = 0;
    static TextPolicy single(const lv_font_t *font, bool ellipsis = false);
    static TextPolicy faces(const lv_font_t *nominal, const lv_font_t *smaller, bool ellipsis = false);
};
struct TextChoice {
    enum class Outcome : uint8_t { Fits, Wrapped, Ellipsis, Overflow };
    const char *text = "";
    const lv_font_t *font = nullptr;
    uint8_t variant = 0, face = 0;
    int width = 0, height = 0; // The chosen text's size (wrapped at the box's width when Wrapped).
    Outcome outcome = Outcome::Fits;
    bool fits() const { return outcome == Outcome::Fits || outcome == Outcome::Wrapped; }
};
// UTF-8 measurement with LVGL's own text layout (lv_text_get_size: glyph widths with fallback fonts,
// kerning, letter and line spacing, line breaks), and the choice of the version and face of a text
// that fits a box. The order: every version in the nominal face, then in each smaller face, then
// wrapped (when allowed), then the shortest version in the smallest face with an ellipsis (when
// allowed) or reported as an overflow. Components call it when their text, font, geometry or the
// language change, never per frame.
class TextFit {
public:
    static lv_point_t measure(const char *text, const lv_font_t *font, int maxWidth = LV_COORD_MAX, int letterSpace = 0,
                              int lineSpace = 0);
    static int width(const char *text, const lv_font_t *font, int letterSpace = 0);
    static int capitalsTop(const lv_font_t *font, int height);
    static TextChoice choose(const TextCandidates &candidates, const TextPolicy &policy, int width, int height);
    // The choice on a label: its text, face and long mode, each written only when it differs.
    static void apply(lv_obj_t *label, const TextChoice &choice,
                      lv_label_long_mode_t fittingMode = LV_LABEL_LONG_MODE_CLIP);
};

// Host diagnostics (OPENOSC_TEXT_DIAGNOSTICS): every text that did not fit its box as designed, with
// what was tried; nothing in firmware builds.
struct TextReport {
    const char *screen, *component;
    uint8_t language;
    TextId id;
    char text[96];
    uint8_t variant;
    int fontHeight;
    int boxWidth, boxHeight, width, height;
    TextChoice::Outcome outcome;
    bool critical;
};
class TextDiagnostics {
public:
#if defined(OPENOSC_TEXT_DIAGNOSTICS)
    static constexpr unsigned Capacity = 512;
    static void screen(const char *name);
    static void report(const char *component, const TextCandidates &candidates, const TextPolicy &policy, const TextChoice &choice,
                       int width, int height);
    // A text a component draws itself (a layer, not a label) into a one-line box: reported when wider.
    static void drawn(const char *component, const char *text, const lv_font_t *font, int width);
    static unsigned count();
    static const TextReport &at(unsigned index);
    static void clear();
#else
    static void screen(const char *) {}
    static void report(const char *, const TextCandidates &, const TextPolicy &, const TextChoice &, int, int) {}
    static void drawn(const char *, const char *, const lv_font_t *, int) {}
#endif
};
} // namespace openosc::ui
