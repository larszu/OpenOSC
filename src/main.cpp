#include "openosc/platform/watchdog.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/input.hpp"
#include "openosc/platform/handoff.hpp"
#include "openosc/platform/recovery_request.hpp"
#include "openosc/platform/reset_record.hpp"
#include "openosc/recovery/controller.hpp"
#include "openosc/update/crc32.hpp"

// This Recovery acts on the application's install request (RecoveryRequest::installSupported looks for it).
extern "C" __attribute__((section(".bootstrap.install_request"), used))
const uint32_t openosc_recovery_install_marker[4] = {
    openosc::RecoveryRequest::InstallMarker[0], openosc::RecoveryRequest::InstallMarker[1],
    openosc::RecoveryRequest::InstallMarker[2], openosc::RecoveryRequest::InstallMarker[3]};

int main() {
    using namespace openosc;
    Display::takeBootFrame(); // Discard a marker left by an older app that did not consume it.
    if (!Board::initialize()) Watchdog::fatal(boot_diagnostics.error);
    Board::delay(30);
    const auto request = RecoveryRequest::take();
    // Recovery itself faulted last time: its menu, not an auto-start into the same fault (taken once).
    const bool faulted = ResetRecord::takeRecoveryFault(ResetRecord::retained());
    const bool menuKeyHeld = (Keypad::read() & Keypad::F2) != 0;
    const bool recoveryRequested = menuKeyHeld || request.recovery || faulted;
    Display screen;
    UpdateOperation update(screen);
    bool logoShown = false;
#ifndef OPENOSC_RAM_TEST
    // Show the logo while CRC checks run. A damaged application still falls back to the menu.
    if (!recoveryRequested) logoShown = screen.initialize(true);
#endif
    boot_diagnostics.factoryCrc = Crc32::compute(reinterpret_cast<const void*>(layout::FactoryBase), layout::FactoryBytes);
#ifndef OPENOSC_RAM_TEST
    if (!recoveryRequested && update.installed()) {
        if (logoShown) screen.offerBootFrame();
        Handoff::jump(layout::VectorBase);
    }
#else
    (void)recoveryRequested;
#endif
    if (!logoShown && !screen.initialize(true)) {
        boot_diagnostics.error = 2;
        Watchdog::fatal(2);
    }
    boot_diagnostics.stage = 3;
    screen.text(12, 82, "RECOVERY", Display::Cyan);
    screen.text(12, 102, "INITIALIZING STORAGE...");
    screen.present();
    NorFlash nor;
    BlockDevice disk(nor);
    Filesystem fs(disk);
    UsbMassStorage usb(disk);
    FatCheckOperation fatCheck(disk, screen);
    bool ready = nor.initialize() && disk.initialize();
    Watchdog::progress();
    // Before FatFs mounts: the dirty flag of an unfinished host session and the factory label.
    Watchdog::expect(RecoveryController::LongOperationMs);
    const bool reconciled = !ready || fatCheck.reconcile();
    // Seed the USB folders on a healthy first install. Leave a damaged volume as found for the checker.
    if (ready && reconciled && !fatCheck.error() && !fatCheck.report().blocked() && !fatCheck.report().fixes())
        fs.mountPrepared();
    RecoveryController controller(screen, nor, fs, usb, update, fatCheck, disk, ready);
    if (!reconciled) controller.reportFatRepairFailure();
    if (request.install && !menuKeyHeld && !faulted) controller.installOnStart(request.name);
    controller.run();
}
