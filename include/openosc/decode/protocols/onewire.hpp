#pragma once
#include "openosc/decode/protocols/types.hpp"

namespace openosc::decoding::protocols {
// 1-Wire at standard speed on one line (DQ, idle high through its pullup), from the lengths of its low
// pulses. The limits are the DS18B20 datasheet's (AC Electrical Characteristics, 1-Wire timing):
//   reset     low for at least 480 us (tRSTL);
//   presence  a low pulse that starts within 300 us after the reset's release: the devices' answer.
//             Within its limits it starts 15..60 us after the release (tPDHIGH) and lasts 60..240 us
//             (tPDLOW), so it is over by 300 us; outside them it is SyncError;
//   slot      any later low pulse: a 1 when the line is back high within 15 us (tLOW1, and tRDV for a
//             bit a device sends), else a 0; a low of more than 120 us (tLOW0) that is no reset is
//             Framing; a slot begun less than 60 us (tSLOT) after the one before it, or less than 480 us
//             (tRSTH) after the reset's release, is SyncError.
// Every limit is compared with one point of tolerance (an edge is known to a point). Overdrive speed is
// not decoded: its slots are shorter than a standard one and are flagged SyncError.
// FsLow says the record cannot tell a 1 from a 0 (15 us are fewer than MinPointsPerBit points). It does
// not cover a master's shortest low: tLOW1 allows 1 us, and a low shorter than a point is not in the
// record at all, so the bits after it shift unseen. No rate the decoder can ask for rules that out.
// Bits are LSB first, eight a byte from the first slot after the presence window. Every slot after the
// ROM command is raw: Search ROM (F0h) and Alarm Search (ECh) send each ROM bit as three slots (the bit,
// its complement, the master's choice), and those slots are packed into bytes like any others, with no
// ROM code or CRC taken from them. One OneWireTransaction
// event from a reset to the last slot before the next reset (that slot's start and 60 us, or its rising
// edge when that is later):
//   field  bits 0-7 the ROM command (the first byte), bit 8 it was received, bits 12-31 the reset low
//          time in points
//   aux    bits 0-7 the ROM code's CRC as computed and bit 8 it was compared (Read ROM 33h and Match
//          ROM 55h: the eight bytes after the command are a ROM code, its last byte the CRC of the seven
//          before it, X8 + X5 + X4 + 1), bits 9-11 the slots after the last whole byte, bits 12-18 their
//          bits (the first in bit 12), bit 19 a presence pulse was seen, bits 24-31 the segment group
//   payload the bytes after the ROM command (CONT segments past 255)
// Flags: NoAck (no presence pulse), CheckFailed (the ROM code's CRC), NotChecked (a ROM code not received
// whole), SyncError, Framing, Note (the reset began before the record: its length a lower bound), Cut
// (the record ends inside a low pulse, or within the 300 us an answer may start in), Open (idle at the
// record's end: more slots may follow), FsLow.
// Slots before the record's first reset: one Cut OneWireFragment.
class OneWireDecoder final : public ProtocolDecoder {
public:
    static constexpr uint32_t ResetLowMinNs = 480000, ResetHighMinNs = 480000, PresenceHighMinNs = 15000, PresenceHighMaxNs = 60000,
                              PresenceLowMinNs = 60000, PresenceLowMaxNs = 240000, SlotMinNs = 60000,
                              SlotLowMaxNs = 120000, OneLowMaxNs = 15000;
    static constexpr uint32_t SpanMask = 0xFFFFF; // 20 bits: any span of a record.
    static constexpr uint32_t CommandSeen = 1u << 8, RomChecked = 1u << 8, Presence = 1u << 19;
    static constexpr uint8_t ReadRom = 0x33, MatchRom = 0x55;
    // False (nothing decoded) when 15 us are fewer than two points at this Fs.
    bool configure(const Rational &samplesPerSecond);
    void start(ResultSet &result, int initialLevel) override;
    void feed(const Transition *transitions, unsigned count, ResultSet &result) override;
    void finish(uint32_t samples, ResultSet &result) override;
    uint32_t dropped() const { return writer_.dropped(); }
    static uint8_t crc8(uint8_t crc, uint8_t byte); // One byte of X8 + X5 + X4 + 1, LSB first, from 0.
    static bool hasCommand(const DecodeEvent &e) { return e.field & CommandSeen; }
    static unsigned command(const DecodeEvent &e) { return e.field & 0xFFu; }
    static uint32_t resetPoints(const DecodeEvent &e) { return e.field >> 12 & SpanMask; }
    static bool presence(const DecodeEvent &e) { return e.aux & Presence; }
    static bool romChecked(const DecodeEvent &e) { return e.aux & RomChecked; }
    static unsigned romCrc(const DecodeEvent &e) { return e.aux & 0xFFu; }
    static unsigned spareBits(const DecodeEvent &e) { return e.aux >> 9 & 7u; }
    static unsigned spareValue(const DecodeEvent &e) { return e.aux >> 12 & 0x7Fu; }
private:
    enum class State : uint8_t { Hunt, Presence, Slots };
    void edge(uint32_t index, int level, ResultSet &result);
    void reset(uint32_t first, uint32_t end, bool fromStart, ResultSet &result);
    void slot(uint32_t first, uint32_t end, ResultSet &result);
    void byte(uint8_t value, uint32_t first, uint32_t last, ResultSet &result);
    void close(uint32_t limit, uint16_t flags, bool judgePresence, ResultSet &result);
    void fragment(uint32_t end, ResultSet &result);
    uint16_t base() const { return low_ ? uint16_t(FsLow) : uint16_t(0); }
    EventWriter writer_;
    uint32_t resetMin_ = 0, resetHighMin_ = 0, answer_ = 0, presenceHighMin_ = 0, presenceHighMax_ = 0,
             presenceLowMin_ = 0, presenceLowMax_ = 0, slotMin_ = 0, slotLowMax_ = 0, oneMax_ = 0;
    uint32_t fall_ = 0, resetEnd_ = 0, lastSlot_ = 0, lastEnd_ = 0, byteFirst_ = 0, fragmentFirst_ = 0;
    int8_t level_ = -1;
    State state_ = State::Hunt;
    uint8_t shift_ = 0, bits_ = 0, crc_ = 0, romBytes_ = 0;
    bool configured_ = false, low_ = false, atStart_ = false, open_ = false, presence_ = false, commandSeen_ = false,
         romCode_ = false, slotSeen_ = false, fragment_ = false;
};
} // namespace openosc::decoding::protocols
