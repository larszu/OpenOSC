#include "openosc/decode/protocols/ir.hpp"

namespace openosc::decoding::protocols {
namespace {
constexpr uint32_t Us = 1000; // ns
} // namespace
bool IrDecoder::configure(const Rational &fs) {
    // Exactly, not rounded: 560 us are BurstUs * Fs / 1e6 points (Fs = numerator / denominator).
    const auto burstAtLeast = [&](uint32_t points) {
        return uint64_t(BurstUs) * fs.numerator >= uint64_t(points) * 1000000u * fs.denominator;
    };
    configured_ = fs.valid() && burstAtLeast(2);
    if (!configured_) return false;
    low_ = !burstAtLeast(MinPointsPerBit);
    const auto at = [&](uint32_t us) { return pointsOfNs(fs, us * Us); };
    leaderMin_ = at(LeaderBurstMinUs);
    leaderLow_ = at(LeaderBurstUs * 3 / 4); leaderHigh_ = at(LeaderBurstUs * 5 / 4);
    spaceDecide_ = at((DataSpaceUs + RepeatSpaceUs) / 2);
    dataLow_ = at(DataSpaceUs * 3 / 4); dataHigh_ = at(DataSpaceUs * 5 / 4);
    repeatLow_ = at(RepeatSpaceUs * 3 / 4); repeatHigh_ = at(RepeatSpaceUs * 5 / 4);
    burstLow_ = at(BurstMinUs); burstHigh_ = at(BurstMaxUs);
    bitDecide_ = pointsOfNs(fs, (ZeroUs + OneUs) * Us / 2);
    zeroLow_ = pointsOfNs(fs, ZeroUs * Us * 3 / 4); zeroHigh_ = pointsOfNs(fs, ZeroUs * Us * 5 / 4);
    oneLow_ = pointsOfNs(fs, OneUs * Us * 3 / 4); oneHigh_ = pointsOfNs(fs, OneUs * Us * 5 / 4);
    return true;
}
void IrDecoder::start(ResultSet &result, int initialLevel) {
    writer_.reset();
    burstStart_ = leaderStart_ = leaderEnd_ = lastBurst_ = lastRise_ = fragmentFirst_ = fragmentLast_ = shift_ = 0;
    flags_ = 0; bits_ = 0;
    level_ = int8_t(initialLevel < 0 ? -1 : initialLevel ? 1 : 0);
    state_ = State::Hunt;
    open_ = fragment_ = fragmentCut_ = false;
    burstKnown_ = level_ == 1; // Low from the record's first point: that burst's start is not known.
    result.initialLevel = int8_t(initialLevel);
}
void IrDecoder::feed(const Transition *transitions, unsigned count, ResultSet &result) {
    if (!configured_) return;
    for (unsigned i = 0; i < count; ++i) {
        const int level = transitions[i].level ? 1 : 0;
        if (level_ < 0) { level_ = int8_t(level ^ 1); burstKnown_ = level_ == 1; }
        if (level == level_) continue;
        level_ = int8_t(level);
        if (level) rise(transitions[i].index, result); else fall(transitions[i].index, result);
    }
}
// A burst starts. In a frame its distance from the burst before it is the bit that burst began.
void IrDecoder::fall(uint32_t index, ResultSet &result) {
    burstStart_ = index; burstKnown_ = true;
    switch (state_) {
    case State::Space: { // The leader's space: a data frame or the repeat frame.
        const uint32_t space = index - leaderEnd_;
        DecodeEvent h;
        h.first = h.last = leaderStart_;
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        h.flags = uint16_t(base() | flags_);
        if (space >= spaceDecide_) {
            if (!within(space, dataLow_, dataHigh_)) h.flags |= SyncError;
            h.kind = IrNecFrame; h.format = makeFormat(DecodeEvent::Bytes, 8);
            writer_.begin(result, h);
            open_ = true;
            state_ = State::Bits; bits_ = 0; shift_ = 0; flags_ = 0; lastBurst_ = index;
        } else {
            if (!within(space, repeatLow_, repeatHigh_)) h.flags |= SyncError;
            h.kind = IrNecRepeat;
            writer_.begin(result, h);
            open_ = true;
            state_ = State::Repeat; flags_ = 0;
        }
        return;
    }
    case State::Bits: {
        const uint32_t distance = index - lastBurst_;
        if (distance > oneHigh_ + 1) { // No bit: the frame ended at its last burst, short of its 32 bits.
            close(lastRise_, Framing, result);
            state_ = State::Idle;
            return;
        }
        const bool one = distance >= bitDecide_;
        if (!(one ? within(distance, oneLow_, oneHigh_) : within(distance, zeroLow_, zeroHigh_)))
            writer_.edit(result).flags |= SyncError;
        if (one) shift_ |= 1u << bits_;
        ++bits_;
        lastBurst_ = index;
        if (bits_ % 8 == 0) writer_.push(result, uint8_t(shift_ >> (bits_ - 8)), index, index);
        return;
    }
    default: return;
    }
}
// A burst ends: a leader by its length, else a bit's burst, the tail, the repeat's burst or a stray one.
void IrDecoder::rise(uint32_t index, ResultSet &result) {
    const uint32_t before = lastRise_; // The end of the burst before this one.
    lastRise_ = index;
    if (!burstKnown_) { stray(0, index); fragmentCut_ = true; return; } // Low since the record began.
    const uint32_t burst = index - burstStart_;
    if (burst >= leaderMin_) {
        if (open_) close(before, Framing, result); // A leader inside a frame: it ended short.
        fragment(burstStart_, result);
        leaderStart_ = burstStart_; leaderEnd_ = index;
        flags_ = within(burst, leaderLow_, leaderHigh_) ? uint16_t(0) : uint16_t(SyncError);
        state_ = State::Space;
        return;
    }
    const bool shapely = within(burst, burstLow_, burstHigh_);
    switch (state_) {
    case State::Bits:
        if (!shapely) writer_.edit(result).flags |= SyncError;
        if (bits_ == Bits) { close(index, 0, result); state_ = State::Idle; } // The tail burst.
        return;
    case State::Repeat:
        if (!shapely) writer_.edit(result).flags |= SyncError;
        close(index, 0, result);
        state_ = State::Idle;
        return;
    default: // Hunt or Idle: a burst outside any frame.
        if (state_ == State::Hunt) fragmentCut_ = true;
        stray(burstStart_, index);
        return;
    }
}
void IrDecoder::close(uint32_t last, uint16_t flags, ResultSet &result) {
    if (!open_) return;
    open_ = false;
    auto &e = writer_.edit(result);
    if (e.kind == IrNecFrame) {
        const uint8_t a = uint8_t(shift_), na = uint8_t(shift_ >> 8), c = uint8_t(shift_ >> 16), nc = uint8_t(shift_ >> 24);
        e.aux |= bits_;
        if (bits_ >= 8) e.field |= a;
        if (bits_ >= 24) e.field |= uint32_t(c) << 8;
        if (bits_ >= 16 && uint8_t(~a) != na) {
            e.field |= uint32_t(na) << 16;
            flags |= Note; // A 16-bit address.
        }
        if (bits_ == Bits && uint8_t(~c) != nc) flags |= CheckFailed;
    }
    writer_.end(result, last, flags);
}
void IrDecoder::stray(uint32_t first, uint32_t last) {
    if (!fragment_) { fragment_ = true; fragmentFirst_ = first; }
    fragmentLast_ = last;
}
void IrDecoder::fragment(uint32_t end, ResultSet &result) {
    if (fragment_) {
        DecodeEvent h;
        h.kind = IrFragment; h.first = fragmentFirst_;
        h.flags = uint16_t(base() | (fragmentCut_ ? uint16_t(DecodeEvent::Cut) : uint16_t(Framing)));
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        writer_.begin(result, h);
        writer_.end(result, fragmentLast_ < end ? fragmentLast_ : end);
    }
    fragment_ = fragmentCut_ = false;
}
void IrDecoder::finish(uint32_t samples, ResultSet &result) {
    if (!configured_) return;
    const bool inBurst = level_ == 0;
    const auto leaderOnly = [&](uint32_t first, uint16_t flags) { // A leader whose frame is past the record.
        fragment(first, result);
        DecodeEvent h;
        h.kind = IrNecFrame; h.first = first; h.format = makeFormat(DecodeEvent::Bytes, 8);
        h.flags = uint16_t(base() | flags | DecodeEvent::Cut);
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        writer_.begin(result, h);
        writer_.end(result, samples);
    };
    if (open_) { // Idle since a burst that is no bit: the frame ended there, short; else the record cuts it.
        const bool ended = state_ == State::Bits && !inBurst && samples - lastBurst_ > oneHigh_ + 1;
        close(ended ? lastRise_ : samples, ended ? uint16_t(Framing) : uint16_t(DecodeEvent::Cut), result);
    } else if (state_ == State::Space) {
        leaderOnly(leaderStart_, flags_);
    } else if (inBurst && burstKnown_ && samples - burstStart_ >= leaderMin_) {
        leaderOnly(burstStart_, 0);
    } else if (inBurst) { // A burst the record cuts, outside any frame.
        if (!burstKnown_ || state_ == State::Hunt) fragmentCut_ = true;
        stray(burstKnown_ ? burstStart_ : 0, samples);
    }
    fragment(samples, result);
    clampToRecord(result, samples);
}
} // namespace openosc::decoding::protocols
