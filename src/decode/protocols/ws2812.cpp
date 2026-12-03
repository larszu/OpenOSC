#include "openosc/decode/protocols/ws2812.hpp"

namespace openosc::decoding::protocols {
namespace {
uint64_t pointsAtLeast(const Rational &fs, uint32_t ns) { // ceil(ns * Fs / 1e9): fs valid, numerator not 0.
    const uint64_t perSecond = uint64_t(1000000000u) * fs.denominator;
    return (uint64_t(ns) * fs.numerator + perSecond - 1) / perSecond;
}
uint64_t pointsAtMost(const Rational &fs, uint32_t ns) { // floor(ns * Fs / 1e9).
    return uint64_t(ns) * fs.numerator / (uint64_t(1000000000u) * fs.denominator);
}
} // namespace
bool Ws2812Decoder::separates(const Rational &fs) {
    if (!fs.valid()) return false;
    const uint64_t decision = pointsAtLeast(fs, DecideNs);
    return pointsAtLeast(fs, T0HNs + HighToleranceNs) < decision && decision <= pointsAtMost(fs, T1HNs - HighToleranceNs);
}
// Every limit in points, once: the fewest points p whose length floor(p * ns a point) is at least `ns`,
// ceil(ns * Fs / 1e9). The comparisons in edge() and finish() are then counts of points.
bool Ws2812Decoder::configure(const Rational &fs) {
    configured_ = false;
    if (!fs.valid()) return false;
    const uint64_t perSecond = uint64_t(1000000000u) * fs.denominator; // ns * Fs = ns * numerator / perSecond.
    const auto atLeast = [&](uint32_t ns) { return uint32_t(pointsAtLeast(fs, ns)); };
    const uint64_t pointNs = (perSecond + fs.numerator - 1) / fs.numerator;
    if (pointNs * 2 > T0HNs) return false;
    const uint32_t point = uint32_t(pointNs);
    low_ = !separates(fs);
    // One point of tolerance: a length within a point of a limit is taken as meeting it.
    resetPoints_ = atLeast(ResetNs - point);
    bitShort_ = atLeast(BitNs - BitToleranceNs - point);
    bitLong_ = atLeast(BitNs + BitToleranceNs + point + 1);
    highShort_ = atLeast(T0HNs - HighToleranceNs - point);
    highLong_ = atLeast(T1HNs + HighToleranceNs + point + 1);
    gapLow_ = atLeast(T0HNs + HighToleranceNs + 1); // Between the codes: over 0.55 us, under 0.65 us.
    gapHigh_ = atLeast(T1HNs - HighToleranceNs);
    onePoints_ = atLeast(DecideNs);
    configured_ = true;
    return true;
}
void Ws2812Decoder::start(ResultSet &result, int initialLevel) {
    writer_.reset();
    rise_ = fall_ = first_ = fragmentFirst_ = shift_ = led_ = 0;
    flags_ = 0; bits_ = 0;
    level_ = int8_t(initialLevel < 0 ? -1 : initialLevel ? 1 : 0);
    lowKnown_ = level_ == 0; // Low from the record's first point: the reset before the first bit counts.
    state_ = State::Hunt;
    fragment_ = level_ == 1; risen_ = false; // High when the record begins: inside a bit.
    result.initialLevel = int8_t(initialLevel);
}
void Ws2812Decoder::feed(const Transition *transitions, unsigned count, ResultSet &result) {
    if (!configured_) return;
    for (unsigned i = 0; i < count; ++i) edge(transitions[i].index, transitions[i].level ? 1 : 0, result);
}
void Ws2812Decoder::edge(uint32_t index, int level, ResultSet &result) {
    if (level_ < 0) { // The level held since the record began.
        level_ = int8_t(level ^ 1);
        lowKnown_ = level_ == 0;
        fragment_ = level_ == 1;
    }
    if (level == level_) return;
    level_ = int8_t(level);
    if (level) {
        const bool reset = lowKnown_ && index - fall_ >= resetPoints_;
        if (reset) { // A new refresh cycle: what is left of the one before ends at its last fall.
            if (state_ == State::Frame && bits_) emit(fall_, bits_ < BitsPerLed ? uint16_t(Framing) : uint16_t(0), result);
            fragment(fall_, result);
            state_ = State::Frame;
            led_ = 0; bits_ = 0; flags_ = 0; shift_ = 0;
        } else if (state_ == State::Hunt) {
            if (!fragment_) { fragment_ = true; fragmentFirst_ = index; }
        } else if (risen_) { // The bit before this one ends here: its whole time is known.
            const uint32_t bit = index - rise_;
            if (bit < bitShort_ || bit >= bitLong_) flags_ |= SyncError;
            if (bits_ == BitsPerLed) emit(index, 0, result);
        }
        rise_ = index; risen_ = true;
        return;
    }
    fall_ = index; lowKnown_ = true;
    if (state_ != State::Frame || !risen_) return;
    const uint32_t high = index - rise_;
    if (high < highShort_ || high >= highLong_) flags_ |= SyncError;
    if (high >= gapLow_ && high < gapHigh_) flags_ |= Ambiguous;
    if (!bits_) first_ = rise_;
    shift_ = shift_ << 1 | (high >= onePoints_ ? 1u : 0u);
    ++bits_;
}
void Ws2812Decoder::emit(uint32_t last, uint16_t flags, ResultSet &result) {
    DecodeEvent h;
    h.kind = Ws2812Pixel; h.first = first_; h.last = last;
    h.field = ++led_ & 0xFFFFu;
    h.aux = (bits_ < BitsPerLed ? uint32_t(bits_) : 0u) | uint32_t(writer_.nextGroup()) << GroupShift;
    h.format = makeFormat(DecodeEvent::Bytes, 8);
    h.flags = uint16_t(base() | flags_ | flags);
    const unsigned whole = bits_ / 8u;
    const uint32_t aligned = shift_ << (BitsPerLed - bits_); // The first bit received in bit 23.
    const uint8_t bytes[3] = {uint8_t(aligned >> 16), uint8_t(aligned >> 8), uint8_t(aligned)};
    writer_.block(result, h, bytes, whole, nullptr, 0);
    bits_ = 0; flags_ = 0; shift_ = 0;
}
void Ws2812Decoder::fragment(uint32_t end, ResultSet &result) {
    if (fragment_ && fragmentFirst_ < end) {
        DecodeEvent h;
        h.kind = Ws2812Fragment; h.first = fragmentFirst_; h.last = end;
        h.flags = uint16_t(DecodeEvent::Cut | base());
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        writer_.block(result, h, nullptr, 0, nullptr, 0);
    }
    fragment_ = false;
}
void Ws2812Decoder::finish(uint32_t samples, ResultSet &result) {
    if (!configured_ || level_ < 0) return;
    if (state_ == State::Hunt) {
        const bool reset = !level_ && samples - fall_ >= resetPoints_;
        fragment(reset ? fall_ : samples, result);
    } else if (level_ == 1) { // The record ends inside a bit: that bit is not known.
        if (bits_ == BitsPerLed) emit(rise_, 0, result);
        first_ = bits_ ? first_ : rise_;
        emit(samples, DecodeEvent::Cut, result);
    } else if (bits_) {
        const bool reset = samples - fall_ >= resetPoints_;
        // A whole LED with no reset in the record after it: more may follow. One not whole: a reset cuts
        // it short (Framing), the record's end leaves it unknown (Cut).
        if (bits_ == BitsPerLed) emit(fall_, reset ? uint16_t(0) : uint16_t(DecodeEvent::Open), result);
        else emit(reset ? fall_ : samples, reset ? uint16_t(Framing) : uint16_t(DecodeEvent::Cut), result);
    }
    clampToRecord(result, samples);
}
} // namespace openosc::decoding::protocols
