#pragma once
#include "openosc/decode/protocols/types.hpp"

namespace openosc::decoding::protocols {
struct MdioOptions {
    uint8_t clockChannel = 0, dataChannel = 1; // Transition::channel of MDC and of MDIO.
    uint32_t windowPoints = 1;                 // As I2cOptions::windowPoints.
    bool valid() const { return clockChannel <= 1 && dataChannel <= 1 && clockChannel != dataChannel; }
};
// MDIO / MDC, the Ethernet PHY management interface (IEEE 802.3 clause 22), on MDC and MDIO. As TI's
// DP83848 (SNLS266E, 6.4.3) and DP83822 (SNLS505H, 7.4.2) datasheets state it: MDIO is latched on MDC's
// rising edge; a frame is <idle><start 01><op 10 read, 01 write><PHY address, 5 bits><register address,
// 5 bits><turnaround: Z0 read, 10 write><16 data bits><idle>, every field MSB first (Figure 6-2: PHY
// address 01100 is 0Ch). MDIO idles high through its pullup; 32 ones of preamble may come first, but a
// PHY may allow them to be suppressed, so at least one idle bit (a 1) before the start's 0 is all that is
// required between frames (6.4.3.3).
// One MdioFrame event from its start's first sampling edge to its last data bit's:
//   field  bits 0-4 the PHY address, 8-12 the register address, 16-17 the op code, 18-19 the start bits as
//          received, 20-21 the turnaround as received, all of a whole frame
//   aux    bits 0-5 the frame's bits received (32 whole), bits 8-15 the ones before its start (the preamble,
//          255 at most), bits 24-31 the segment group
//   payload the 16 data bits (Words16), once received
// Flags: NoAck (a read whose turnaround's second bit is not the PHY's 0: no PHY answered), Framing (an op
// code of 00 or 11, a write turnaround other than 10, or no idle bit after the frame before), Note (start
// bits 00: a clause 45 frame, its fields shown by position only), Ambiguous (a frame found before the
// record shows 32 consecutive ones, or an MDIO edge within the window of a sampling edge), Cut
// (the record ends inside the frame), FsLow (a whole MDC half period under
// ceil(MinPointsPerBit / 2) = 3 points). MDC may stop between frames (and inside one): pauses end nothing.
// Bits before the first idle bit of the record: one Cut MdioFragment.
class MdioDecoder final : public ProtocolDecoder {
public:
    static constexpr unsigned FrameBits = 32, PreambleBits = 32;
    static constexpr uint32_t Read = 2, Write = 1; // Op codes.
    bool configure(const MdioOptions &options);
    // initialLevel: CH1's level (-1 unknown), as I2cDecoder; initialLevel(channel, level) sets either line.
    void start(ResultSet &result, int initialLevel) override;
    void initialLevel(uint8_t channel, int level);
    void feed(const Transition *transitions, unsigned count, ResultSet &result) override;
    void finish(uint32_t samples, ResultSet &result) override;
    uint32_t dropped() const { return writer_.dropped(); }
    uint32_t windowOverflows() const { return queue_.overflows(); }
    static unsigned phy(const DecodeEvent &e) { return e.field & 0x1Fu; }
    static unsigned reg(const DecodeEvent &e) { return e.field >> 8 & 0x1Fu; }
    static unsigned op(const DecodeEvent &e) { return e.field >> 16 & 3u; }
    static unsigned startBits(const DecodeEvent &e) { return e.field >> 18 & 3u; }
    static unsigned turnaround(const DecodeEvent &e) { return e.field >> 20 & 3u; }
    // 'R' or 'W' for a clause 22 read or write (start 01, op code 10 or 01), else 0: a clause 45 frame
    // or an op code of 00 or 11.
    static char direction(const DecodeEvent &e) {
        return startBits(e) != 1 ? 0 : op(e) == Read ? 'R' : op(e) == Write ? 'W' : 0;
    }
    static unsigned bits(const DecodeEvent &e) { return e.aux & 63u; }
    static unsigned preamble(const DecodeEvent &e) { return e.aux >> 8 & 0xFFu; }
private:
    enum class State : uint8_t { Hunt, Idle, Frame };
    void process(const CoincidenceQueue::Item &item, ResultSet &result);
    void clock(const Transition &t, bool ambiguous, ResultSet &result);
    void bit(unsigned value, uint32_t index, bool ambiguous, ResultSet &result);
    void close(uint32_t last, uint16_t flags, ResultSet &result);
    void stray(uint32_t index);
    void fragment(ResultSet &result);
    MdioOptions options_;
    CoincidenceQueue queue_;
    EventWriter writer_;
    uint32_t lastEdge_ = 0, frameLast_ = 0, fragmentFirst_ = 0, fragmentLast_ = 0, shift_ = 0;
    uint16_t flags_ = 0;
    uint8_t bits_ = 0, ones_ = 0, consecutiveOnes_ = 0;
    int8_t clock_ = -1, data_ = -1;
    State state_ = State::Hunt;
    bool configured_ = false, seenEdge_ = false, aligned_ = false, idleAfter_ = true, fragment_ = false, low_ = false;
};
} // namespace openosc::decoding::protocols
