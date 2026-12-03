#include "openosc/decode/protocols/mdio.hpp"

namespace openosc::decoding::protocols {
namespace {
constexpr uint32_t MinHalfPeriod = (MinPointsPerBit + 1) / 2; // As SpiDecoder.
} // namespace
bool MdioDecoder::configure(const MdioOptions &options) {
    options_ = options;
    configured_ = options.valid();
    return configured_;
}
void MdioDecoder::start(ResultSet &result, int level) {
    writer_.reset();
    queue_.reset(options_.windowPoints, options_.clockChannel);
    lastEdge_ = frameLast_ = fragmentFirst_ = fragmentLast_ = shift_ = 0;
    flags_ = 0; bits_ = ones_ = consecutiveOnes_ = 0;
    clock_ = data_ = -1;
    state_ = State::Hunt;
    seenEdge_ = aligned_ = fragment_ = low_ = false;
    idleAfter_ = true;
    initialLevel(0, level);
    result.initialLevel = int8_t(level);
}
void MdioDecoder::initialLevel(uint8_t channel, int level) {
    const int8_t value = int8_t(level < 0 ? -1 : level ? 1 : 0);
    if (channel == options_.clockChannel) clock_ = value;
    if (channel == options_.dataChannel) data_ = value;
}
void MdioDecoder::feed(const Transition *transitions, unsigned count, ResultSet &result) {
    if (!configured_) return;
    CoincidenceQueue::Item item;
    for (unsigned i = 0; i < count; ++i) {
        if (queue_.full() && queue_.pop(item, CoincidenceQueue::Pop::Full)) process(item, result);
        queue_.push(transitions[i]);
        while (queue_.pop(item, CoincidenceQueue::Pop::Ready)) process(item, result);
    }
}
void MdioDecoder::process(const CoincidenceQueue::Item &item, ResultSet &result) {
    if (item.t.channel == options_.clockChannel) { clock(item.t, item.ambiguous, result); return; }
    if (item.t.channel == options_.dataChannel) data_ = int8_t(item.t.level ? 1 : 0); // Latched at the next rising MDC.
}
void MdioDecoder::clock(const Transition &t, bool ambiguous, ResultSet &result) {
    const int8_t level = int8_t(t.level ? 1 : 0);
    if (clock_ < 0) clock_ = int8_t(level ^ 1);
    if (level == clock_) return;
    clock_ = level;
    if (seenEdge_ && t.index - lastEdge_ < MinHalfPeriod) low_ = true; // A whole half period too short.
    lastEdge_ = t.index; seenEdge_ = true;
    if (!level) return; // MDIO is latched on the rising edge.
    if (data_ < 0) { ambiguous = true; } // MDIO's level not known yet.
    bit(data_ > 0 ? 1u : 0u, t.index, ambiguous, result);
    low_ = false;
}
// One bit latched at `index`. Outside a frame a 0 after at least one 1 starts one.
void MdioDecoder::bit(unsigned value, uint32_t index, bool ambiguous, ResultSet &result) {
    if (!value || ambiguous) consecutiveOnes_ = 0;
    else if (consecutiveOnes_ < PreambleBits) ++consecutiveOnes_;
    if (consecutiveOnes_ == PreambleBits) aligned_ = true;
    if (state_ != State::Frame) {
        if (value) {
            idleAfter_ = true;
            if (ones_ < 255) ++ones_;
            if (state_ == State::Hunt) { stray(index); fragment(result); state_ = State::Idle; } // The first idle bit.
            return;
        }
        if (state_ == State::Hunt) { stray(index); ones_ = 0; return; } // No idle bit seen yet: inside something.
        DecodeEvent h;
        h.kind = MdioFrame; h.first = h.last = index;
        h.format = makeFormat(DecodeEvent::Words16, 16);
        h.aux = uint32_t(ones_) << 8 | uint32_t(writer_.nextGroup()) << GroupShift;
        h.flags = uint16_t((aligned_ ? 0 : Ambiguous) | (idleAfter_ ? 0 : Framing) | (ambiguous ? Ambiguous : 0) |
                           (low_ ? FsLow : 0));
        writer_.begin(result, h);
        state_ = State::Frame; shift_ = 0; bits_ = 1; ones_ = 0; flags_ = 0; frameLast_ = index;
        return;
    }
    if (ambiguous) flags_ |= Ambiguous;
    if (low_) flags_ |= FsLow;
    shift_ = shift_ << 1 | value;
    ++bits_;
    frameLast_ = index;
    if (bits_ == FrameBits) {
        writer_.push(result, uint16_t(shift_), index, index);
        close(index, 0, result);
        state_ = State::Idle;
        idleAfter_ = false;
    }
}
// shift_ holds the bits after the first start bit: start's second bit, op 2, PHY 5, register 5, TA 2, data 16.
void MdioDecoder::close(uint32_t last, uint16_t flags, ResultSet &result) {
    auto &e = writer_.edit(result);
    flags |= flags_;
    e.aux |= bits_;
    if (bits_ == FrameBits) {
        const uint32_t s = shift_; // 31 bits: start bit 2 at bit 30.
        const unsigned start = s >> 30 & 1u, opcode = s >> 28 & 3u, phy = s >> 23 & 0x1Fu, reg = s >> 18 & 0x1Fu,
                       ta = s >> 16 & 3u;
        e.field = phy | reg << 8 | opcode << 16 | start << 18 | ta << 20;
        if (!start) flags |= Note; // ST 00: clause 45.
        else if (opcode != Read && opcode != Write) flags |= Framing;
        else if (opcode == Read && (ta & 1u)) flags |= NoAck; // The PHY drives the second turnaround bit to 0.
        else if (opcode == Write && ta != 2u) flags |= Framing;
    }
    writer_.end(result, last, flags);
}
void MdioDecoder::stray(uint32_t index) {
    if (!fragment_) { fragment_ = true; fragmentFirst_ = index; }
    fragmentLast_ = index;
}
void MdioDecoder::fragment(ResultSet &result) {
    if (fragment_ && fragmentFirst_ < fragmentLast_) {
        DecodeEvent h;
        h.kind = MdioFragment; h.first = fragmentFirst_;
        h.flags = DecodeEvent::Cut;
        h.aux = uint32_t(writer_.nextGroup()) << GroupShift;
        writer_.begin(result, h);
        writer_.end(result, fragmentLast_);
    }
    fragment_ = false;
}
void MdioDecoder::finish(uint32_t samples, ResultSet &result) {
    if (!configured_) return;
    CoincidenceQueue::Item item;
    while (queue_.pop(item, CoincidenceQueue::Pop::End)) process(item, result);
    if (state_ == State::Frame) close(frameLast_, DecodeEvent::Cut, result);
    else if (state_ == State::Hunt) fragment(result);
    clampToRecord(result, samples);
}
} // namespace openosc::decoding::protocols
