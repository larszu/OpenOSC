#include "openosc/ui/scope/painter.hpp"

namespace openosc::plot {
void Painter::grid() {
    const auto &options = model_.options();
    const auto mode = options.grid;
    if (mode == Grid::None || !options.gridBrightness) // At 0 % the grid is the background: nothing to draw.
        return;
    const int w = lv_area_get_width(&area_) - 1, h = lv_area_get_height(&area_) - 1;
    if (w < 1 || h < 1) return;
    constexpr int columns = PlotFrame::HorizontalDivisions, ticks = 5;
    const bool square = options.usesSquareGrid();
    const int rows = PlotFrame::verticalDivisions(square), midY = h / 2;
    // Signed offsets truncate towards the centre, as the voltage axis does.
    const int rowOrigin = square ? midY : 0;
    const auto rowY = [rowOrigin, h](int step, int steps) { return rowOrigin + step * h / steps; };
    // Its brightness (GitHub #86) is one opaque colour over the background, as the grid at 100 %.
    Path path(layer_, area_, ColorShade::toward(palette_.grid, palette_.background, options.gridBrightness), 255, 1,
              model_.statistics());
    const auto horizontal = [&path, w](int y) {
        path.vertex(0, y);
        path.vertex(w, y);
        path.gap();
    };
    if (mode != Grid::Axes) {
        for (int i = 0; i <= columns; ++i) {
            const int x = i * w / columns;
            path.vertex(x, 0);
            path.vertex(x, h);
            path.gap();
        }
        const int first = square ? -rows / 2 : 0;
        const int last = square ? rows / 2 : rows;
        // The frame cuts off the outer half divisions of the square grid.
        if (square && rowY(first, rows) > 0) horizontal(0);
        for (int i = first; i <= last; ++i)
            horizontal(rowY(i, rows));
        if (square && rowY(last, rows) < h) horizontal(h);
    } else {
        horizontal(midY);
        path.vertex(w / 2, 0);
        path.vertex(w / 2, h);
        path.gap();
    }
    if (mode == Grid::Full) {
        for (int i = 1; i < columns * ticks; ++i)
            if (i % ticks) {
                const int x = i * w / (columns * ticks);
                path.vertex(x, midY - 2);
                path.vertex(x, midY + 2);
                path.gap();
            }
        const int steps = rows * ticks;
        const int first = square ? -steps / 2 : 1;
        const int last = square ? steps / 2 : steps - 1;
        for (int i = first; i <= last; ++i)
            if (i % ticks) {
                const int y = rowY(i, steps);
                path.vertex(w / 2 - 2, y);
                path.vertex(w / 2 + 2, y);
                path.gap();
            }
    }
}
} // namespace openosc::plot
