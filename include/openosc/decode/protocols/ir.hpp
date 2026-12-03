#pragma once
#include "openosc/decode/protocols/types.hpp"

namespace openosc::decoding::protocols {
// Infrared remote codes on the output of an IR receiver module (its OUT pin: idle high, low while a
// burst of carrier is received). The carrier itself is not decoded: a raw 38 kHz line never makes a
// leader and stays one fragment. Formats: NEC (pulse distance), the one so far.
// NEC, as Vishay "Data Formats for IR Remote Control" (document 80071) and TI SLAA644B (5.1) state it:
//   leader  a 9 ms burst, then 4.5 ms of space before a data frame (Vishay, TI) or 2.25 ms before the
//           repeat frame's 560 us burst (TI, Figure 14);
//   bit     a 560 us burst (TI); its value by the distance from its burst to the next one: 1.125 ms a 0,
//           2.25 ms a 1 (Vishay); 32 bits, each byte LSB first (TI, Figure 13): address, address
//           inverted, command, command inverted; a 560 us tail burst ends the last bit (TI).
// Neither document gives tolerances: every window below is this decoder's own choice. A burst of 6.75 ms
// or more is a leader. Distances and the leader's space are decided at the middle between their two
// values (1.6875 ms, 3.375 ms) and are SyncError outside +-25 % of them; a bit's burst is SyncError
// outside 280..1120 us (half to twice 560 us: receiver modules stretch and shorten bursts). A distance
// over 2.8125 ms (2.25 ms + 25 %) is no bit: it ends a frame. The frame periods the two documents give
// (108 and 110 ms) are not checked.
// Events, each from its leader's first point to the end of its last burst:
//   IrNecFrame   field bits 0-7 the address low byte, 8-15 the command, 16-23 the extended address
//                high byte (when received), aux bits 0-5 the bits
//                received (32 for a whole frame), bits 24-31 the segment group; payload the whole bytes
//                received, as sent (address, ~address, command, ~command).
//   IrNecRepeat  the repeat frame (leader, 2.25 ms, a burst): no payload.
//   IrFragment   bursts before the record's first leader (Cut), or between frames (Framing).
// Flags: CheckFailed (the fourth byte is not the third inverted), Note (the second byte is not the first
// inverted: a 16-bit address, both bytes shown), Framing (a frame ended before its 32nd bit), SyncError,
// Cut (the record ends inside a frame), FsLow (560 us are fewer than MinPointsPerBit points).
class IrDecoder final : public ProtocolDecoder {
public:
    static constexpr uint32_t LeaderBurstUs = 9000, LeaderBurstMinUs = 6750, DataSpaceUs = 4500, RepeatSpaceUs = 2250,
                              BurstUs = 560, BurstMinUs = 280, BurstMaxUs = 1120, ZeroUs = 1125, OneUs = 2250;
    static constexpr unsigned Bits = 32;
    // False (nothing decoded) when 560 us are fewer than two points at this Fs.
    bool configure(const Rational &samplesPerSecond);
    void start(ResultSet &result, int initialLevel) override;
    void feed(const Transition *transitions, unsigned count, ResultSet &result) override;
    void finish(uint32_t samples, ResultSet &result) override;
    uint32_t dropped() const { return writer_.dropped(); }
    static unsigned addressBits(const DecodeEvent &e) { return e.flags & Note ? 16u : 8u; }
    static unsigned address(const DecodeEvent &e) { return (e.field & 0xFFu) | (e.field >> 8 & 0xFF00u); }
    static unsigned command(const DecodeEvent &e) { return e.field >> 8 & 0xFFu; }
    static unsigned bits(const DecodeEvent &e) { return e.aux & 63u; }
private:
    enum class State : uint8_t { Hunt, Idle, Space, Bits, Repeat };
    void fall(uint32_t index, ResultSet &result);
    void rise(uint32_t index, ResultSet &result);
    void close(uint32_t last, uint16_t flags, ResultSet &result); // The open frame, whole or not.
    void stray(uint32_t first, uint32_t last);                     // A burst outside any frame.
    void fragment(uint32_t end, ResultSet &result);
    uint16_t base() const { return low_ ? uint16_t(FsLow) : uint16_t(0); }
    bool within(uint32_t points, uint32_t low, uint32_t high) const { return points + 1 >= low && points <= high + 1; }
    EventWriter writer_;
    // Points of each limit (pointsOfNs).
    uint32_t leaderMin_ = 0, leaderLow_ = 0, leaderHigh_ = 0, spaceDecide_ = 0, dataLow_ = 0, dataHigh_ = 0, repeatLow_ = 0,
             repeatHigh_ = 0, burstLow_ = 0, burstHigh_ = 0, bitDecide_ = 0, zeroLow_ = 0, zeroHigh_ = 0,
             oneLow_ = 0, oneHigh_ = 0;
    uint32_t burstStart_ = 0, leaderStart_ = 0, leaderEnd_ = 0, lastBurst_ = 0, lastRise_ = 0, fragmentFirst_ = 0,
             fragmentLast_ = 0, shift_ = 0;
    uint16_t flags_ = 0;
    int8_t level_ = -1;
    State state_ = State::Hunt;
    uint8_t bits_ = 0;
    bool configured_ = false, low_ = false, open_ = false, fragment_ = false, fragmentCut_ = false, burstKnown_ = false;
};
} // namespace openosc::decoding::protocols
