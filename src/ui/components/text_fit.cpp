#include "openosc/ui/components/text_fit.hpp"
#include "openosc/i18n/utf8.hpp"
#include <cstring>
#include <initializer_list>

namespace openosc::ui {
TextCandidates TextCandidates::of(TextId id) {
    TextCandidates c;
    c.id = id;
    for (auto v : {i18n::Variant::Full, i18n::Variant::Short, i18n::Variant::Compact}) {
        const char *text = tr(id, v);
        if (c.count && !std::strcmp(text, c.text[c.count - 1])) continue; // A variant the language does not give.
        c.text[c.count] = text;
        c.variant[c.count++] = uint8_t(v);
    }
    return c;
}
TextCandidates TextCandidates::of(const char *text) {
    TextCandidates c;
    c.text[0] = text ? text : "";
    c.count = 1;
    return c;
}
TextPolicy TextPolicy::single(const lv_font_t *font, bool ellipsis) {
    TextPolicy p;
    p.fonts[0] = font;
    p.fontCount = 1;
    p.ellipsis = ellipsis;
    return p;
}
TextPolicy TextPolicy::faces(const lv_font_t *nominal, const lv_font_t *smaller, bool ellipsis) {
    TextPolicy p = single(nominal, ellipsis);
    if (smaller && smaller != nominal) p.fonts[p.fontCount++] = smaller;
    return p;
}
lv_point_t TextFit::measure(const char *text, const lv_font_t *font, int maxWidth, int letterSpace, int lineSpace) {
    lv_point_t size{0, 0};
    if (font) lv_text_get_size(&size, text ? text : "", font, letterSpace, lineSpace, maxWidth, LV_TEXT_FLAG_NONE);
    return size;
}
int TextFit::width(const char *text, const lv_font_t *font, int letterSpace) {
    return measure(text, font, LV_COORD_MAX, letterSpace).x;
}
int TextFit::capitalsTop(const lv_font_t *font, int height) {
    if (!font) return 0;
    const int line = lv_font_get_line_height(font);
    lv_font_glyph_dsc_t capital;
    if (!lv_font_get_glyph_dsc(font, &capital, 'H', 0)) return (height - line) / 2; // A face without capitals: its line.
    const int foot = line - font->base_line - capital.ofs_y; // Under the capitals, from the line's top.
    return (height - (2 * foot - int(capital.box_h))) / 2;
}
TextChoice TextFit::choose(const TextCandidates &candidates, const TextPolicy &policy, int width, int height) {
    TextChoice choice;
    const unsigned faces = policy.fontCount ? policy.fontCount : 1;
    if (!candidates.count || !policy.fonts[0]) return choice;
    for (unsigned f = 0; f < faces; ++f) // Every version in a face before the next smaller face.
        for (unsigned v = 0; v < candidates.count; ++v) {
            const auto size = measure(candidates.text[v], policy.fonts[f], LV_COORD_MAX, policy.letterSpace, policy.lineSpace);
            if (size.x <= width && size.y <= height)
                return {candidates.text[v], policy.fonts[f], candidates.variant[v], uint8_t(f), int(size.x), int(size.y), TextChoice::Outcome::Fits};
        }
    if (policy.wrap)
        for (unsigned f = 0; f < faces; ++f)
            for (unsigned v = 0; v < candidates.count; ++v) {
                const auto size = measure(candidates.text[v], policy.fonts[f], width, policy.letterSpace, policy.lineSpace);
                if (size.x <= width && size.y <= height)
                    return {candidates.text[v], policy.fonts[f], candidates.variant[v], uint8_t(f), int(size.x), int(size.y),
                            TextChoice::Outcome::Wrapped};
            }
    const unsigned last = candidates.count - 1;
    const auto *font = policy.fonts[faces - 1];
    const auto size = measure(candidates.text[last], font, policy.wrap ? width : LV_COORD_MAX, policy.letterSpace, policy.lineSpace);
    choice = {candidates.text[last], font, candidates.variant[last], uint8_t(faces - 1), int(size.x), int(size.y),
              policy.ellipsis && !policy.critical ? TextChoice::Outcome::Ellipsis : TextChoice::Outcome::Overflow};
    return choice;
}
void TextFit::apply(lv_obj_t *label, const TextChoice &choice, lv_label_long_mode_t fittingMode) {
    if (std::strcmp(lv_label_get_text(label), choice.text)) lv_label_set_text(label, choice.text);
    if (choice.font && lv_obj_get_style_text_font(label, LV_PART_MAIN) != choice.font) lv_obj_set_style_text_font(label, choice.font, 0);
    const auto mode = choice.outcome == TextChoice::Outcome::Fits      ? fittingMode
                      : choice.outcome == TextChoice::Outcome::Wrapped ? LV_LABEL_LONG_MODE_WRAP
                      : choice.outcome == TextChoice::Outcome::Ellipsis ? LV_LABEL_LONG_MODE_DOTS
                                                                        : LV_LABEL_LONG_MODE_CLIP;
    if (lv_label_get_long_mode(label) != mode) lv_label_set_long_mode(label, mode);
}

#if defined(OPENOSC_TEXT_DIAGNOSTICS)
namespace {
TextReport reports[TextDiagnostics::Capacity];
unsigned reported = 0;
const char *current = "";
} // namespace
void TextDiagnostics::screen(const char *name) { current = name ? name : ""; }
void TextDiagnostics::report(const char *component, const TextCandidates &candidates, const TextPolicy &policy,
                             const TextChoice &choice, int width, int height) {
    if (choice.outcome == TextChoice::Outcome::Fits || choice.outcome == TextChoice::Outcome::Wrapped) return;
    char full[sizeof reports[0].text];
    utf8::copy(full, sizeof full, candidates.text[0]); // As stored: the text whatever version was shown.
    for (unsigned i = 0; i < reported; ++i) // Each text once per language, screen and component.
        if (reports[i].language == i18n::language() && reports[i].screen == current && !std::strcmp(reports[i].component, component) &&
            !std::strcmp(reports[i].text, full))
            return;
    if (reported >= Capacity) return;
    auto &r = reports[reported++];
    r.screen = current;
    r.component = component;
    r.language = i18n::language();
    r.id = candidates.id;
    std::memcpy(r.text, full, sizeof r.text);
    r.variant = choice.variant;
    r.fontHeight = choice.font ? lv_font_get_line_height(choice.font) : 0;
    r.boxWidth = width; r.boxHeight = height; r.width = choice.width; r.height = choice.height;
    r.outcome = choice.outcome;
    r.critical = policy.critical;
}
void TextDiagnostics::drawn(const char *component, const char *text, const lv_font_t *font, int width) {
    const auto size = TextFit::measure(text, font);
    if (size.x <= width) return;
    TextChoice choice;
    choice.text = text; choice.font = font; choice.width = int(size.x); choice.height = int(size.y);
    choice.outcome = TextChoice::Outcome::Overflow;
    TextPolicy policy = TextPolicy::single(font);
    report(component, TextCandidates::of(text), policy, choice, width, lv_font_get_line_height(font));
}
unsigned TextDiagnostics::count() { return reported; }
const TextReport &TextDiagnostics::at(unsigned index) { return reports[index < reported ? index : 0]; }
void TextDiagnostics::clear() { reported = 0; }
#endif
} // namespace openosc::ui
