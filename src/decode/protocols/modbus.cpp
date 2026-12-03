#include "openosc/decode/protocols/modbus.hpp"

namespace openosc::decoding::protocols {
namespace {
constexpr unsigned CrcShift = 16;
// One point of tolerance on both gaps: an edge is known to a point.
bool atLeast(uint32_t points, uint32_t limit) { return points + 1 >= limit; }
} // namespace
uint16_t ModbusDecoder::crc16(uint16_t crc, uint8_t byte) {
    crc ^= byte;
    for (unsigned i = 0; i < 8; ++i) crc = uint16_t(crc & 1u ? (crc >> 1) ^ 0xA001u : crc >> 1);
    return crc;
}
bool ModbusDecoder::configure(const ModbusOptions &options, const Rational &fs) {
    inverted_ = options.inverted;
    format_ = CharacterFormat{};
    format_.parity = options.parity; format_.stopHalfBits = options.stopHalfBits;
    configured_ = options.valid() && BitClock::of(fs, options.baud, clock_);
    if (!configured_) return false;
    if (options.baud > FixedTimingAbove) { t15_ = pointsOfNs(fs, InterCharacterNs); t35_ = pointsOfNs(fs, InterFrameNs); }
    else { t15_ = clock_.points(format_.milliBits() * 3u / 2u); t35_ = clock_.points(format_.milliBits() * 7u / 2u); }
    return true;
}
void ModbusDecoder::start(ResultSet &result, int initialLevel) {
    writer_.reset(); rx_.cancel();
    markSince_ = lastEnd_ = frameFirst_ = fragmentFirst_ = 0;
    crc_ = 0xFFFF; count_ = released_ = 0; heldCount_ = function_ = 0;
    level_ = int8_t(initialLevel < 0 ? -1 : (initialLevel ? 1 : 0) ^ int(inverted_));
    markKnown_ = level_ == 1; // At mark from the record's first point: the idle before the first START counts.
    state_ = State::Hunt;
    fragment_ = overflow_ = false;
    if (level_ == 0) fragment_ = true; // At space when the record begins: inside something.
    result.initialLevel = int8_t(initialLevel);
}
void ModbusDecoder::feed(const Transition *transitions, unsigned count, ResultSet &result) {
    if (!configured_) return;
    for (unsigned i = 0; i < count; ++i) edge(transitions[i].index, (transitions[i].level ? 1 : 0) ^ int(inverted_), result);
}
uint32_t ModbusDecoder::silentPoints(uint32_t end) const {
    const uint32_t start = lastEnd_ > markSince_ ? lastEnd_ : markSince_;
    return end > start ? end - start : 0;
}
void ModbusDecoder::edge(uint32_t index, int level, ResultSet &result) {
    if (level_ < 0) { // The level held since the record began.
        level_ = int8_t(level ^ 1);
        markKnown_ = level_ == 1;
        if (level_ == 0) fragment_ = true;
    }
    if (level == level_) return;
    if (rx_.active() && rx_.advance(index, level_)) character(result);
    else if (level == 0 && rx_.inLaterStop()) { rx_.cutStop(index); character(result); } // START in the second stop bit.
    level_ = int8_t(level);
    if (level) { markSince_ = index; markKnown_ = true; return; }
    if (rx_.active()) return; // An edge inside a character.
    if (state_ == State::Hunt) {
        if (!markKnown_ || !atLeast(index - markSince_, t35_)) { // Not known to be a frame's first START.
            if (!fragment_) { fragment_ = true; fragmentFirst_ = index; }
            return;
        }
        fragment(markSince_, result);
        state_ = State::Idle;
    }
    if (state_ == State::Frame) {
        const uint32_t gap = silentPoints(index);
        if (atLeast(gap, t35_)) close(true, index, result);
        else if (gap > t15_ + 1) writer_.edit(result).flags |= SyncError;
    }
    if (state_ == State::Idle) {
        state_ = State::Frame;
        frameFirst_ = index;
        crc_ = 0xFFFF; count_ = released_ = 0; heldCount_ = function_ = 0;
        overflow_ = false;
    }
    rx_.begin(format_, clock_, index);
}
void ModbusDecoder::character(ResultSet &result) {
    if (state_ != State::Frame) return;
    if (rx_.falseStart()) { // A glitch: no character. Before the first one there is no frame yet.
        if (!count_) state_ = State::Idle;
        return;
    }
    const uint8_t value = uint8_t(rx_.value());
    lastEnd_ = rx_.end();
    const bool opens = !count_;
    if (count_ < Saturated) ++count_; // Stops, not wraps: overflow_ already marks a frame this long.
    if (opens) { // The address: the unit opens with it.
        DecodeEvent h;
        h.kind = ModbusFrame; h.first = h.last = frameFirst_;
        h.field = value;
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        h.format = makeFormat(DecodeEvent::Bytes, 8);
        h.flags = base();
        writer_.begin(result, h);
    }
    if (count_ > MaximumFrame) overflow_ = true;
    uint16_t flags = 0;
    if (!rx_.parityOk()) flags |= ParityError;
    if (!rx_.stopOk()) flags |= Framing;
    if (flags) writer_.edit(result).flags |= flags;
    // The last two bytes of a frame are its CRC, known only once the frame ends: two bytes are held back.
    if (heldCount_ == 2) release(result);
    held_[heldCount_++] = {rx_.start(), rx_.end(), value};
}
void ModbusDecoder::release(ResultSet &result) {
    const Held byte = held_[0];
    held_[0] = held_[1];
    --heldCount_;
    crc_ = crc16(crc_, byte.value);
    const bool address = !released_;
    if (released_ < Saturated) ++released_;
    if (address) return; // The address is in the field.
    if (released_ == 2) function_ = byte.value;
    if (released_ <= MaximumFrame - 2) writer_.push(result, byte.value, byte.first, byte.last);
}
// complete: a silent interval ended the frame, so its last two bytes are the CRC. Else the record ends
// first and every byte received is data.
void ModbusDecoder::close(bool complete, uint32_t limit, ResultSet &result) {
    if (state_ != State::Frame) return;
    state_ = State::Idle;
    if (!count_) return;
    uint16_t flags = 0;
    if (complete && count_ >= 4) {
        const uint16_t received = uint16_t(held_[0].value | held_[1].value << 8); // The low byte first.
        auto &e = writer_.edit(result);
        e.field |= uint32_t(crc_) << CrcShift;
        e.aux |= received | CrcChecked;
        if (received != crc_) flags |= CheckFailed;
        if (function_ & 0x80u) flags |= Note;
        if (overflow_) flags |= Framing;
    } else {
        while (heldCount_) release(result);
        flags |= NotChecked;
        flags |= complete ? uint16_t(Framing) : uint16_t(DecodeEvent::Cut);
    }
    writer_.end(result, lastEnd_ < limit ? lastEnd_ : limit, flags);
}
void ModbusDecoder::fragment(uint32_t end, ResultSet &result) {
    if (fragment_ && fragmentFirst_ < end) {
        DecodeEvent h;
        h.kind = ModbusFragment; h.first = fragmentFirst_;
        h.flags = uint16_t(DecodeEvent::Cut | base());
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        writer_.begin(result, h);
        writer_.end(result, end);
    }
    fragment_ = false;
}
void ModbusDecoder::finish(uint32_t samples, ResultSet &result) {
    if (!configured_) return;
    if (rx_.active() && rx_.advance(samples, level_)) character(result);
    if (rx_.inLaterStop()) { rx_.endOfRecord(samples); character(result); }
    const bool inside = rx_.active(); // A character goes on past the record.
    rx_.cancel();
    if (state_ == State::Frame) {
        if (inside) lastEnd_ = samples;
        const bool silent = !inside && level_ == 1 && atLeast(silentPoints(samples), t35_);
        close(silent, samples, result);
    } else if (state_ == State::Hunt) {
        fragment(samples, result);
    }
    clampToRecord(result, samples);
}
} // namespace openosc::decoding::protocols
