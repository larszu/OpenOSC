#pragma once
#include "openosc/decode/protocols/uart.hpp"

namespace openosc::decoding::protocols {
struct ModbusOptions {
    uint32_t baud = 19200;
    Parity parity = Parity::Even; // The specification's default; without parity it asks for two stop bits.
    uint8_t stopHalfBits = 2;     // 2, 3 or 4: 1, 1.5 or 2 stop bits.
    bool inverted = false;        // The line idles low.
    bool valid() const { return baud && parity <= Parity::Space && stopHalfBits >= 2 && stopHalfBits <= 4; }
};
// Modbus RTU on one logic line, MARK = 1: an RS-485 pair's CH1 - CH2, a receiver's RO or a UART line.
// By "MODBUS over Serial Line Specification and Implementation Guide V1.02" (2.5.1):
//   character  8 data bits, LSB first, with the configured parity and stop bits (CharacterReceiver);
//   frame      characters with no more than 1.5 character times between them (t1.5), ended by a silent
//              interval of at least 3.5 character times (t3.5); above 19200 Bd the fixed 750 us and
//              1.750 ms. A gap between t1.5 and t3.5 keeps the frame and is SyncError;
//   layout     address, function code, 0..252 data bytes, CRC low byte, CRC high byte: at most 256 bytes;
//   CRC        over every byte before it, from FFFFh, polynomial A001h (2.5.1.2, appendix B).
// One ModbusFrame event from its first START to its last stop bit:
//   field  bits 0-7 the address (0 broadcast), bits 16-31 the CRC as computed
//   aux    bits 0-15 the CRC as received, bit 16 it was compared, bits 24-31 the segment group
//   payload the PDU: the function code, then the data (1..253 bytes)
// Flags: CheckFailed (the CRC), ParityError, Framing (a stop bit at space, a frame of fewer than four
// bytes, bytes past 256), SyncError, Note (an exception response: the function code with its top bit
// set), NotChecked (no CRC known: a short frame, or one the record cuts), Cut (the frame runs past the
// record: every byte received is then data), FsLow.
// The first frame needs 3.5 character times of idle before it: activity before that is one Cut
// ModbusFragment.
class ModbusDecoder final : public ProtocolDecoder {
public:
    static constexpr uint32_t FixedTimingAbove = 19200, InterCharacterNs = 750000, InterFrameNs = 1750000;
    static constexpr unsigned MaximumFrame = 256;
    static constexpr uint32_t CrcChecked = 1u << 16;
    // False (nothing decoded) for invalid options or a bit outside 2..2^24 points.
    bool configure(const ModbusOptions &options, const Rational &samplesPerSecond);
    void start(ResultSet &result, int initialLevel) override;
    void feed(const Transition *transitions, unsigned count, ResultSet &result) override;
    void finish(uint32_t samples, ResultSet &result) override;
    uint32_t dropped() const { return writer_.dropped(); }
    static uint16_t crc16(uint16_t crc, uint8_t byte); // One byte of the CRC, the register from FFFFh.
    static unsigned address(const DecodeEvent &e) { return e.field & 0xFFu; }
    static bool crcChecked(const DecodeEvent &e) { return e.aux & CrcChecked; }
    static unsigned crcReceived(const DecodeEvent &e) { return e.aux & 0xFFFFu; }
    static unsigned crcCalculated(const DecodeEvent &e) { return e.field >> 16; }
private:
    enum class State : uint8_t { Hunt, Idle, Frame };
    struct Held { uint32_t first, last; uint8_t value; };
    void edge(uint32_t index, int level, ResultSet &result);
    void character(ResultSet &result);
    void release(ResultSet &result); // The oldest held byte is no CRC byte: into the CRC and the payload.
    void close(bool complete, uint32_t limit, ResultSet &result);
    void fragment(uint32_t end, ResultSet &result);
    uint32_t silentPoints(uint32_t end) const;
    uint16_t base() const { return clock_.low() ? uint16_t(FsLow) : uint16_t(0); }
    BitClock clock_;
    CharacterFormat format_;
    CharacterReceiver rx_;
    EventWriter writer_;
    Held held_[2]{};
    uint32_t t15_ = 0, t35_ = 0, markSince_ = 0, lastEnd_ = 0, frameFirst_ = 0, fragmentFirst_ = 0;
    static constexpr uint16_t Saturated = 0xFFFF; // count_ and released_ stop here.
    uint16_t crc_ = 0xFFFF, count_ = 0, released_ = 0;
    int8_t level_ = -1;
    State state_ = State::Hunt;
    uint8_t heldCount_ = 0, function_ = 0;
    bool configured_ = false, inverted_ = false, markKnown_ = false, fragment_ = false, overflow_ = false;
};
} // namespace openosc::decoding::protocols
