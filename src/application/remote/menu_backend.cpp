// Menus and settings over SCPI (GitHub #333): the engine's requests to the controller (remote/menus.cpp,
// remote/settings.cpp).
#include "openosc/application/scpi_backend.hpp"
#include "openosc/application/controller.hpp"
#include "openosc/application/menu_rows.hpp"
#include "openosc/platform/board.hpp"

namespace openosc {
int16_t InstrumentBackend::menuRead(scpi::Menu menu, const char *name, scpi::MenuRow &row) {
    MenuRequest request; request.op = MenuRequest::Op::Read; request.row = &row;
    return application_.remoteMenu(menu, name, request, Board::milliseconds());
}
int16_t InstrumentBackend::menuOption(scpi::Menu menu, const char *name, unsigned index, char *text, size_t size, unsigned &total) {
    MenuRequest request; request.op = MenuRequest::Op::Option;
    request.option = index; request.total = &total; request.text = text; request.size = size;
    total = 0;
    if (size) *text = 0;
    return application_.remoteMenu(menu, name, request, Board::milliseconds());
}
int16_t InstrumentBackend::menuWrite(scpi::Menu menu, const char *name, const int32_t *value, bool &capture) {
    MenuRequest request; request.op = MenuRequest::Op::Write; request.value = value;
    capture = false; request.writer = this; request.capture = &capture;
    return application_.remoteMenu(menu, name, request, Board::milliseconds());
}
int16_t InstrumentBackend::menuAction(scpi::Menu menu, const char *name, bool &capture) {
    MenuRequest request; request.op = MenuRequest::Op::Write;
    capture = false; request.writer = this; request.capture = &capture;
    return application_.remoteAction(menu, name, request, Board::milliseconds());
}
int16_t InstrumentBackend::settingWrite(const char *path, const char *value, bool &capture) {
    MenuRequest request; request.op = MenuRequest::Op::Write;
    capture = false; request.writer = this; request.capture = &capture;
    return application_.remoteSetting(path, value, request, Board::milliseconds());
}
} // namespace openosc
