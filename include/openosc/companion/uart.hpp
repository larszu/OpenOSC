#pragma once
#include "openosc/companion/uart_samples.hpp"

namespace openosc::companion {
// The module's UART on the SWD pins, by DMA: PA14 sends (BDMA2 writes the high byte of GPIOA ODR a
// bit at a time, LPTIM2), PA13 is sampled four times a bit (LPTIM3) into the SRAM4 scratch. The
// timers run from PLL3_R or CLKP (CKPER from HSI), whichever divides the speed (UartClock). A
// transaction sends encoded frames and, when asked, samples the reply right after them: the
// interrupt of the last bit starts the sampling, so the main loop's pace never stretches it.
class Uart {
public:
    enum class Result { Idle, Busy, Done, Interrupted, Fault, PinConflict };
    bool open();
    bool probeOwnsClock() const;
    static bool debugAllowed();
    void close();
    void wake(bool high);
    bool waking() const { return wakeHigh_; }
    uint32_t wakeChangedAt() const { return wakeChangedAt_; }
    // A speed of Speeds[] a clock divides into whole timer ticks; Baud after open(). It takes effect
    // with the next send(), the timers stopped.
    bool supports(unsigned baud) const;
    bool speed(unsigned baud);
    unsigned baud() const { return baud_; }
    // The most encoded bytes a transaction sends. The ring reuses this storage after TX.
    static unsigned capacity();
    static unsigned capacityAt(unsigned baud); // Keep the long-frame TX time bounded at slow rates.
    // A transaction: begin() lends the scratch, the frames are encoded into area(), send() starts it.
    // False from begin(): the scratch is in use (nothing changed).
    bool begin();
    uint8_t *area(unsigned bytes);
    bool send(unsigned bytes, bool collectReply);
    void cancel(); // Between begin() and send(): the scratch back, nothing sent.
    Result poll(Frame &reply);
    static void yieldBus();
private:
    void collect();
    void stopHardware();
    void finish(Result result);
    void receive(); // From the ring's interrupts (half and whole).
    static void transmitted();
    uint32_t clockHz() const;
    void applyClock();
    inline static Uart *owner_ = nullptr;
    char *scratch_ = nullptr;
    uint32_t pll3Hz_ = 0, clkpHz_ = 0, started_ = 0, limit_ = 0, wakeChangedAt_ = 0;
    UartClock::Source source_ = UartClock::Source::None, applied_ = UartClock::Source::None;
    unsigned baud_ = Baud, txBytes_ = 0, rxSamples_ = 0, halves_ = 0;
    volatile Result result_ = Result::Idle; // The interrupts end a transaction.
    Frame reply_{};
    bool receiving_ = false, wakeHigh_ = false;
};
}
