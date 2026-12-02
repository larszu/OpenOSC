#pragma once
#include <algorithm>

namespace openosc::plot {
// A text's box on the plot (plot coordinates), as Painter::text and Painter::tag draw it: Height rows.
struct LabelBox {
    static constexpr int Height = 14;
    int x = 0, y = 0, width = 0;
    constexpr bool empty() const { return width <= 0; }
    constexpr bool overlaps(const LabelBox &o) const {
        return !empty() && !o.empty() && x < o.x + o.width && o.x < x + width && y < o.y + Height && o.y < y + Height;
    }
};
// The FFT view's labels (Painter::spectrum()): the caption with 0 Hz left and the span's end right
// in the top line, or in two lines when they do not fit; the scale's top end (0 dBFS or the linear
// Vpk/cnt value) under them and its bottom end (-80 dBFS) at the right edge. The widths are the
// texts' boxes (textWidth + 2); topWidth is the linear end's (unused for dBFS).
struct SpectrumLabels {
    bool row = true; // Caption, 0 Hz and the span's end share the top line.
    int noteRows = 0; // The part of the status note that extends into the plot.
    LabelBox caption, low, high, top, bottom;
    static constexpr SpectrumLabels of(int width, int height, int captionWidth, int lowWidth, int highWidth, bool dbfs,
                                       int topWidth, int noteRows = 0) {
        SpectrumLabels l;
        l.row = lowWidth + captionWidth + highWidth + 16 <= width;
        l.noteRows = noteRows;
        const int scaleY = noteRows + (l.row ? 17 : 32);
        l.caption = {l.row ? std::clamp((width - captionWidth) / 2, lowWidth + 8, width - highWidth - 8 - captionWidth) : 4, 2,
                     captionWidth};
        l.caption.y += noteRows;
        l.low = {4, noteRows + (l.row ? 2 : 17), lowWidth};
        l.high = {width - highWidth - 2, l.low.y, highWidth};
        l.top = dbfs ? LabelBox{width - 12, scaleY, 12} : LabelBox{width - topWidth - 2, scaleY, topWidth};
        if (dbfs) l.bottom = {width - 24, std::max(height - 28, scaleY + LabelBox::Height), 24};
        return l;
    }
    struct Place { int x, y; };
    // A level cursor's tag of width, asked at (x, y) beside its line's right end: the scale ends
    // stay see-through over the trace, so the tag keeps clear of them instead. A tag that would
    // meet the top line(s) goes under them and moves left of a scale end it would meet. The
    // line spans the plot, so the tag still marks it.
    constexpr Place level(int x, int y, int width) const {
        y = std::max(y, noteRows);
        const LabelBox asked{x, y, width};
        if (asked.overlaps(caption) || asked.overlaps(low) || asked.overlaps(high)) y = high.y + LabelBox::Height;
        for (const auto *end : {&top, &bottom})
            if (end->overlaps({x, y, width})) x = end->x - width - 1;
        return {std::max(x, 0), y};
    }
    // Both level tags: the second moves left of the first where they would meet (both lines near
    // the top line, where level() puts both tags on its lower edge, or both at the plot's foot).
    struct Pair { Place a, b; };
    constexpr Pair levels(int x, int ya, int yb, int width) const {
        const auto a = level(x, ya, width);
        auto b = level(x, yb, width);
        if (LabelBox{a.x, a.y, width}.overlaps({b.x, b.y, width})) b = level(a.x - width - 1, b.y, width);
        return {a, b};
    }
};
} // namespace openosc::plot
