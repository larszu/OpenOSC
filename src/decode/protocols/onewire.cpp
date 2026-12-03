#include "openosc/decode/protocols/onewire.hpp"

namespace openosc::decoding::protocols {
namespace {
constexpr unsigned ResetShift = 12, SpareCountShift = 9, SpareBitsShift = 12;
uint32_t span(uint32_t points) { return points > OneWireDecoder::SpanMask ? OneWireDecoder::SpanMask : points; }
// One point of tolerance on every limit: an edge is known to a point.
bool atLeast(uint32_t points, uint32_t limit) { return points + 1 >= limit; }
bool atMost(uint32_t points, uint32_t limit) { return points <= limit + 1; }
} // namespace
uint8_t OneWireDecoder::crc8(uint8_t crc, uint8_t byte) {
    for (unsigned i = 0; i < 8; ++i) {
        const bool mix = (crc ^ byte) & 1u;
        crc >>= 1; byte >>= 1;
        if (mix) crc ^= 0x8C; // X8 + X5 + X4 + 1, reflected.
    }
    return crc;
}
bool OneWireDecoder::configure(const Rational &fs) {
    oneMax_ = pointsOfNs(fs, OneLowMaxNs);
    configured_ = fs.valid() && oneMax_ >= 2;
    if (!configured_) return false;
    low_ = oneMax_ < MinPointsPerBit;
    resetMin_ = pointsOfNs(fs, ResetLowMinNs); resetHighMin_ = pointsOfNs(fs, ResetHighMinNs);
    answer_ = pointsOfNs(fs, PresenceHighMaxNs + PresenceLowMaxNs); // An answer within its limits is over by then.
    presenceHighMin_ = pointsOfNs(fs, PresenceHighMinNs); presenceHighMax_ = pointsOfNs(fs, PresenceHighMaxNs);
    presenceLowMin_ = pointsOfNs(fs, PresenceLowMinNs); presenceLowMax_ = pointsOfNs(fs, PresenceLowMaxNs);
    slotMin_ = pointsOfNs(fs, SlotMinNs); slotLowMax_ = pointsOfNs(fs, SlotLowMaxNs);
    return true;
}
void OneWireDecoder::start(ResultSet &result, int initialLevel) {
    writer_.reset();
    fall_ = resetEnd_ = lastSlot_ = lastEnd_ = byteFirst_ = fragmentFirst_ = 0;
    level_ = int8_t(initialLevel < 0 ? -1 : initialLevel ? 1 : 0);
    atStart_ = level_ == 0;
    state_ = State::Hunt;
    shift_ = bits_ = crc_ = romBytes_ = 0;
    open_ = presence_ = commandSeen_ = romCode_ = slotSeen_ = fragment_ = false;
    result.initialLevel = int8_t(initialLevel);
}
void OneWireDecoder::feed(const Transition *transitions, unsigned count, ResultSet &result) {
    if (!configured_) return;
    for (unsigned i = 0; i < count; ++i) edge(transitions[i].index, transitions[i].level ? 1 : 0, result);
}
void OneWireDecoder::edge(uint32_t index, int level, ResultSet &result) {
    if (level_ < 0) { level_ = int8_t(level ^ 1); atStart_ = level_ == 0; } // The level held since the record began.
    if (level == level_) return;
    level_ = int8_t(level);
    if (!level) {
        fall_ = index;
        if (state_ == State::Hunt && !fragment_) { fragment_ = true; fragmentFirst_ = index; }
        return;
    }
    const bool fromStart = atStart_; // Low since the record began: its length is a lower bound.
    atStart_ = false;
    if (atLeast(index - fall_, resetMin_)) { reset(fall_, index, fromStart, result); return; }
    if (state_ == State::Hunt) {
        if (fromStart && !fragment_) { fragment_ = true; fragmentFirst_ = 0; }
        return;
    }
    if (state_ == State::Presence) {
        const uint32_t after = fall_ - resetEnd_;
        if (atMost(after, answer_)) { // The devices' answer.
            const uint32_t length = index - fall_;
            auto &e = writer_.edit(result);
            // A second pulse in the window is late by this rule too: in-limit answers always overlap.
            if (presence_ || !atLeast(after, presenceHighMin_) || !atMost(after, presenceHighMax_) ||
                !atLeast(length, presenceLowMin_) || !atMost(length, presenceLowMax_))
                e.flags |= SyncError;
            presence_ = true;
            e.aux |= Presence;
            lastEnd_ = index;
            return;
        }
        if (!presence_) writer_.edit(result).flags |= NoAck;
        if (!atLeast(after, resetHighMin_)) writer_.edit(result).flags |= SyncError; // A slot before tRSTH is over.
        state_ = State::Slots;
    }
    slot(fall_, index, result);
}
void OneWireDecoder::reset(uint32_t first, uint32_t end, bool fromStart, ResultSet &result) {
    close(first, 0, true, result);
    fragment(first, result);
    DecodeEvent h;
    h.kind = OneWireTransaction; h.first = h.last = first;
    h.field = span(end - first) << ResetShift;
    h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
    h.format = makeFormat(DecodeEvent::Bytes, 8);
    h.flags = uint16_t(base() | (fromStart ? Note : 0));
    writer_.begin(result, h);
    open_ = true;
    state_ = State::Presence;
    resetEnd_ = lastEnd_ = end;
    shift_ = bits_ = crc_ = romBytes_ = 0;
    presence_ = commandSeen_ = romCode_ = slotSeen_ = false;
}
void OneWireDecoder::slot(uint32_t first, uint32_t end, ResultSet &result) {
    const uint32_t length = end - first;
    uint16_t flags = 0;
    if (!atMost(length, slotLowMax_)) flags |= Framing; // Longer than a 0, shorter than a reset.
    if (slotSeen_ && !atLeast(first - lastSlot_, slotMin_)) flags |= SyncError;
    if (flags) writer_.edit(result).flags |= flags;
    lastSlot_ = first; slotSeen_ = true;
    if (!bits_) byteFirst_ = first;
    if (atMost(length, oneMax_)) shift_ = uint8_t(shift_ | 1u << bits_);
    lastEnd_ = end > first + slotMin_ ? end : first + slotMin_;
    if (++bits_ < 8) return;
    const uint8_t value = shift_;
    shift_ = bits_ = 0;
    byte(value, byteFirst_, lastEnd_, result);
}
void OneWireDecoder::byte(uint8_t value, uint32_t first, uint32_t last, ResultSet &result) {
    if (!commandSeen_) {
        commandSeen_ = true;
        writer_.edit(result).field |= value | CommandSeen;
        romCode_ = value == ReadRom || value == MatchRom;
        return;
    }
    writer_.push(result, value, first, last);
    if (!romCode_ || romBytes_ >= 8) return;
    if (++romBytes_ < 8) { crc_ = crc8(crc_, value); return; }
    auto &e = writer_.edit(result); // The eighth byte: the CRC of the seven before it.
    e.aux |= crc_ | RomChecked;
    if (value != crc_) e.flags |= CheckFailed;
}
// The open transaction ends at its last slot (never past `limit`). judgePresence: the time an answer may
// start in is over, so a reset without one is NoAck.
void OneWireDecoder::close(uint32_t limit, uint16_t flags, bool judgePresence, ResultSet &result) {
    if (!open_) return;
    open_ = false;
    auto &e = writer_.edit(result);
    if (judgePresence && !presence_) e.flags |= NoAck;
    if (bits_) e.aux |= uint32_t(bits_) << SpareCountShift | uint32_t(shift_ & 0x7Fu) << SpareBitsShift;
    if (romCode_ && romBytes_ < 8) e.flags |= NotChecked;
    writer_.end(result, lastEnd_ < limit ? lastEnd_ : limit, flags);
}
void OneWireDecoder::fragment(uint32_t end, ResultSet &result) {
    if (fragment_ && fragmentFirst_ < end) {
        DecodeEvent h;
        h.kind = OneWireFragment; h.first = fragmentFirst_;
        h.flags = uint16_t(DecodeEvent::Cut | base());
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        writer_.begin(result, h);
        writer_.end(result, end);
    }
    fragment_ = false;
}
void OneWireDecoder::finish(uint32_t samples, ResultSet &result) {
    if (!configured_) return;
    if (level_ < 0) return; // No edge and no level: nothing is known.
    if (level_ == 0) {
        const uint32_t first = atStart_ ? 0 : fall_;
        if (atLeast(samples - first, resetMin_)) { // A reset goes on at the record's end.
            reset(first, samples, atStart_, result);
            close(samples, DecodeEvent::Cut, false, result);
        } else if (open_) {
            lastEnd_ = samples; // Inside a presence pulse or a slot.
            close(samples, DecodeEvent::Cut, false, result);
        } else {
            if (!fragment_) { fragment_ = true; fragmentFirst_ = first; }
            fragment(samples, result);
        }
    } else if (open_) {
        const bool waiting = state_ == State::Presence && !presence_ && samples - resetEnd_ < answer_;
        if (waiting) { lastEnd_ = samples; close(samples, DecodeEvent::Cut, false, result); } // The answer may be past the record.
        else close(samples, DecodeEvent::Open, state_ == State::Presence, result);
    }
    fragment(samples, result);
    clampToRecord(result, samples);
}
} // namespace openosc::decoding::protocols
