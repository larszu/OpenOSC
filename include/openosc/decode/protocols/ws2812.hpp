#pragma once
#include "openosc/decode/protocols/types.hpp"

namespace openosc::decoding::protocols {
// WS2812 / WS2812B ("NeoPixel") on one line (DIN, idle low), from the lengths of its high and low
// times. The limits are the original WS2812B datasheet's ("Data transfer time", TH + TL = 1.25 us
// +-600 ns):
//   0 code  high 0.4 us +-150 ns (T0H);
//   1 code  high 0.8 us +-150 ns (T1H);
//   reset   low for 50 us or more (RES): the next bit is the first of LED 1. The WS2812B-V5 latches only
//           after 280 us of low: on such a strip a low of 50..280 us inside a refresh cycle starts a new
//           count here while the LEDs go on shifting.
// A bit is a 1 when its high time is 0.6 us or more, the middle of the gap between the two codes
// (0.55..0.65 us); a high time inside that gap is Ambiguous. SyncError: a high time under 0.25 us or
// over 0.95 us, or a bit (rise to rise) under 0.65 us or over 1.85 us that no reset ends. The limits
// other than the 0.6 us decision are compared with one point of tolerance. configure() turns every limit
// into points once: an edge is then compared as a count of points.
// Bits are MSB first, 24 a LED in the order green, red, blue ("Composition of 24bit data"). One
// Ws2812Pixel event a LED, from its first rise to the end of its last bit (the next rise, or that bit's
// fall before a reset or the record's end):
//   field  the LED's number in its refresh cycle, from 1
//   aux    bits 0-4 the bits received of a LED that is not whole (1..23), bits 24-31 the segment group
//   payload green, red, blue (the whole bytes of a LED that is not whole)
// Flags: Ambiguous, SyncError, Framing (a reset before the LED's 24th bit), Cut (the record ends before
// it), Open (the last LED of the record, no reset after it: more may follow), FsLow (separates() false:
// a code within its limits can be measured on the wrong side of the decision).
// The first refresh cycle needs its reset in the record: bits before the first 50 us of low are one Cut
// Ws2812Fragment. The WS2812's own times (T0H 0.35 us, T1H 0.7 us) fall on the same sides of 0.6 us.
// Four-byte LEDs (RGBW) are not decoded.
class Ws2812Decoder final : public ProtocolDecoder {
public:
    static constexpr uint32_t T0HNs = 400, T1HNs = 800, HighToleranceNs = 150, DecideNs = 600, BitNs = 1250,
                              BitToleranceNs = 600, ResetNs = 50000;
    static constexpr unsigned BitsPerLed = 24;
    // False (nothing decoded) when 0.4 us are fewer than two points at this Fs.
    bool configure(const Rational &samplesPerSecond);
    // An edge is known to a point, so a high time t is measured as floor(t Fs) or ceil(t Fs) points. True
    // when every 0 code (up to 0.55 us) measures under the decision (0.6 us rounded up to points) and every
    // 1 code (from 0.65 us) at or over it, whatever the edges' phase: ceil(0.55 us Fs) < ceil(0.6 us Fs)
    // <= floor(0.65 us Fs). Always at 20 MS/s or more (0.05 us is a point); below that only at some rates.
    static bool separates(const Rational &samplesPerSecond);
    void start(ResultSet &result, int initialLevel) override;
    void feed(const Transition *transitions, unsigned count, ResultSet &result) override;
    void finish(uint32_t samples, ResultSet &result) override;
    uint32_t dropped() const { return writer_.dropped(); }
    static unsigned led(const DecodeEvent &e) { return e.field & 0xFFFFu; }
    static unsigned partialBits(const DecodeEvent &e) { return e.aux & 31u; }
private:
    enum class State : uint8_t { Hunt, Frame };
    void edge(uint32_t index, int level, ResultSet &result);
    void emit(uint32_t last, uint16_t flags, ResultSet &result); // The LED in progress, whole or not.
    void fragment(uint32_t end, ResultSet &result);
    uint16_t base() const { return low_ ? uint16_t(FsLow) : uint16_t(0); }
    EventWriter writer_;
    // The fewest points whose length is at least the limit (ns rounded down, as an edge is known).
    uint32_t resetPoints_ = 0, bitShort_ = 0, bitLong_ = 0, highShort_ = 0, highLong_ = 0, gapLow_ = 0, gapHigh_ = 0,
             onePoints_ = 0;
    uint32_t rise_ = 0, fall_ = 0, first_ = 0, fragmentFirst_ = 0, shift_ = 0, led_ = 0;
    uint16_t flags_ = 0;
    int8_t level_ = -1;
    State state_ = State::Hunt;
    uint8_t bits_ = 0;
    bool configured_ = false, low_ = false, lowKnown_ = false, fragment_ = false, risen_ = false;
};
} // namespace openosc::decoding::protocols
