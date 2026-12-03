// 1-Wire decoder (src/decode/protocols/onewire.cpp) on a synthetic DQ line, a point a microsecond
// (1 MS/s). A transaction here is a 500 us reset, a 120 us presence pulse 30 us after it and slots of
// 70 us: a 1 is 5 us low, a 0 is 60 us low. The limits tested are the DS18B20 datasheet's.
#include "openosc/decode/export/csv_stream.hpp"
#include "openosc/decode/protocols/onewire.hpp"
#include "openosc/decode/table_text.hpp"
#include <unity.h>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
ResultSet result;
constexpr uint16_t Problems = uint16_t(ErrorFlags | NotChecked | FsLow | Note) | uint16_t(DecodeEvent::Cut);
// A ROM code with a right CRC: family 02h, serial 0000 01B8 1Ch, CRC A2h (LSB first on the line).
const uint8_t Rom[] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xA2};

// A line idling high. `unit`: microseconds a point (1: 1 MS/s; 5: 200 kS/s).
struct Line {
    std::vector<uint8_t> levels;
    uint32_t unit = 1;
    void hold(int level, uint32_t us) { levels.insert(levels.end(), us / unit, uint8_t(level)); }
    void reset(uint32_t us = 500) { hold(0, us); }
    // The devices' answer, then idle to the end of the 480 us after the reset.
    void presence(uint32_t delay = 30, uint32_t low = 120) {
        hold(1, delay);
        hold(0, low);
        hold(1, 500 - delay - low);
    }
    void bit(int value) {
        hold(0, value ? 5 : 60);
        hold(1, value ? 65 : 10);
    }
    void byte(uint8_t value) { for (unsigned i = 0; i < 8; ++i) bit((value >> i) & 1); }
    void bytes(std::initializer_list<uint8_t> values) { for (const uint8_t value : values) byte(value); }
    void transaction(std::initializer_list<uint8_t> values) {
        reset();
        presence();
        bytes(values);
    }
    uint32_t points() const { return uint32_t(levels.size()); }
    std::vector<Transition> transitions() const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, levels[i], 0});
        return out;
    }
};

void decode(const Line &line) {
    OneWireDecoder decoder;
    const Rational fs{1000000 / line.unit, 1};
    TEST_ASSERT_TRUE(decoder.configure(fs));
    result.reset(RecordKey{}, 0, Protocol::OneWire);
    result.samplesPerSecond = fs;
    decoder.start(result, line.levels.front());
    const auto t = line.transitions();
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}
// The first of two transactions: closed by the second one's reset.
Line closed(std::initializer_list<uint8_t> values, uint32_t unit = 1) {
    Line line;
    line.unit = unit;
    line.hold(1, 100);
    line.transaction(values);
    line.hold(1, 100);
    line.transaction({0xCC});
    line.hold(1, 100);
    return line;
}
} // namespace

void setUp() {}
void tearDown() {}

// The CRC catalogue's check value of CRC-8/MAXIM-DOW: the ASCII digits "123456789" give A1h.
void test_crc8_matches_the_published_check_value() {
    uint8_t crc = 0;
    for (const char c : {'1', '2', '3', '4', '5', '6', '7', '8', '9'}) crc = OneWireDecoder::crc8(crc, uint8_t(c));
    TEST_ASSERT_EQUAL_HEX8(0xA1, crc);
    crc = 0;
    for (unsigned i = 0; i < 7; ++i) crc = OneWireDecoder::crc8(crc, Rom[i]);
    TEST_ASSERT_EQUAL_HEX8(Rom[7], crc);
}

void test_transaction_with_reset_presence_and_bytes() {
    const Line line = closed({0xCC, 0x44, 0x00, 0xFF});
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &e = result.event(0);
    const uint8_t data[] = {0x44, 0x00, 0xFF};
    TEST_ASSERT_EQUAL_HEX8(OneWireTransaction, e.kind);
    TEST_ASSERT_TRUE(OneWireDecoder::hasCommand(e));
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(e)); // Skip ROM.
    TEST_ASSERT_EQUAL_UINT8(3, e.count);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(data, result.pool(e.payload), 3);
    TEST_ASSERT_TRUE(OneWireDecoder::presence(e));
    TEST_ASSERT_EQUAL_UINT32(500, OneWireDecoder::resetPoints(e));
    TEST_ASSERT_EQUAL_UINT32(100, e.first); // The reset's first point.
    TEST_ASSERT_EQUAL_UINT32(100 + 500 + 500 + 31 * 70 + 60, e.last); // The last slot's start and 60 us (tSLOT).
    TEST_ASSERT_EQUAL_UINT(0, OneWireDecoder::spareBits(e));
    TEST_ASSERT_BITS_LOW(Problems | uint16_t(DecodeEvent::Open), e.flags);
    // Idle after the second transaction at the record's end: more slots may follow.
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(1)));
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Open, result.event(1).flags);
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

void test_rom_code_crc() {
    decode(closed({0x33, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], Rom[7]})); // Read ROM.
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_UINT8(8, result.event(0).count);
    TEST_ASSERT_TRUE(OneWireDecoder::romChecked(result.event(0)));
    TEST_ASSERT_EQUAL_HEX8(0xA2, OneWireDecoder::romCrc(result.event(0)));
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);

    decode(closed({0x55, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], 0xA3, 0xBE})); // Match ROM, a wrong CRC.
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(0xA2, OneWireDecoder::romCrc(result.event(0))); // As computed.
    TEST_ASSERT_EQUAL_UINT8(9, result.event(0).count);

    decode(closed({0x33, Rom[0], Rom[1], Rom[2]})); // The ROM code not whole.
    TEST_ASSERT_BITS_HIGH(NotChecked, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(CheckFailed, result.event(0).flags);
    TEST_ASSERT_FALSE(OneWireDecoder::romChecked(result.event(0)));

    decode(closed({0xCC, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], 0x00})); // Skip ROM: no ROM code follows.
    TEST_ASSERT_FALSE(OneWireDecoder::romChecked(result.event(0)));
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
}

void test_reset_without_presence_is_no_ack() {
    Line line;
    line.hold(1, 100);
    line.reset();
    line.hold(1, 500); // Nobody answers in the 480 us after it.
    line.bytes({0xCC});
    line.hold(1, 100);
    line.transaction({0xCC});
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_HIGH(NoAck, result.event(0).flags);
    TEST_ASSERT_FALSE(OneWireDecoder::presence(result.event(0)));
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(0))); // The slots are still read.
    TEST_ASSERT_BITS_LOW(NoAck, result.event(1).flags);

    Line last; // The same when the record ends before another reset.
    last.hold(1, 100);
    last.reset();
    last.hold(1, 500);
    last.bytes({0xCC});
    last.hold(1, 100);
    decode(last);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(NoAck, result.event(0).flags);
}

void test_presence_outside_its_limits_is_a_timing_error() {
    const struct { uint32_t delay, low; bool bad; } cases[] = {
        {30, 120, false}, {60, 60, false}, {15, 240, false}, // tPDHIGH 15..60 us, tPDLOW 60..240 us.
        {14, 120, false}, {13, 120, true}, {100, 120, true}, {30, 40, true}, {30, 300, true}};
    for (const auto &c : cases) {
        Line line;
        line.hold(1, 100);
        line.reset();
        line.presence(c.delay, c.low);
        line.bytes({0xCC});
        line.hold(1, 100);
        decode(line);
        TEST_ASSERT_EQUAL_UINT(1, result.count());
        TEST_ASSERT_TRUE(OneWireDecoder::presence(result.event(0)));
        TEST_ASSERT_EQUAL(c.bad, (result.event(0).flags & SyncError) != 0);
        TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(0)));
    }
    Line twice; // Two separate pulses in the window: in-limit answers always overlap.
    twice.hold(1, 100);
    twice.reset();
    twice.hold(1, 30); twice.hold(0, 60); twice.hold(1, 30); twice.hold(0, 60); twice.hold(1, 320);
    twice.bytes({0xCC});
    twice.hold(1, 100);
    decode(twice);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(SyncError, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(0)));
}

// Back high within 15 us is a 1 (one point of tolerance: 16 here); held longer, as a device does for
// a 0 it sends, is a 0.
// The first slot may begin 480 us (tRSTH) after the reset's release, where the answer's time has long
// ended: it is a slot, with every bit in its place. Earlier than that it is still a slot, begun too soon.
void test_first_slot_after_the_reset() {
    const struct { uint32_t idle; bool presence, early; } cases[] = {
        {480, true, false}, {479, true, false}, {481, true, false}, {480, false, false}, {400, true, true}, {310, false, true}};
    for (const auto &c : cases) {
        Line line;
        line.hold(1, 100);
        line.reset();
        if (c.presence) { line.hold(1, 30); line.hold(0, 120); line.hold(1, c.idle - 150); }
        else line.hold(1, c.idle);
        line.bytes({0x33, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], Rom[7]});
        line.hold(1, 100);
        decode(line);
        TEST_ASSERT_EQUAL_UINT(1, result.count());
        const auto &e = result.event(0);
        TEST_ASSERT_EQUAL_HEX8(0x33, OneWireDecoder::command(e));
        TEST_ASSERT_EQUAL_UINT8(8, e.count);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(Rom, result.pool(e.payload), 8);
        TEST_ASSERT_EQUAL(c.presence, OneWireDecoder::presence(e));
        TEST_ASSERT_EQUAL(!c.presence, (e.flags & NoAck) != 0);
        TEST_ASSERT_EQUAL(c.early, (e.flags & SyncError) != 0);
        TEST_ASSERT_BITS_LOW(CheckFailed | Framing, e.flags);
    }
}

void test_bit_value_by_the_low_time() {
    Line line;
    line.hold(1, 100);
    line.reset();
    line.presence();
    const uint32_t lows[] = {1, 16, 17, 30, 60, 120, 15, 5}; // Bits 0..7: 1 1 0 0 0 0 1 1.
    for (const uint32_t low : lows) { line.hold(0, low); line.hold(1, 130 - low); }
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(0xC3, OneWireDecoder::command(result.event(0)));
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
}

void test_low_between_a_slot_and_a_reset_is_framing() {
    Line line;
    line.hold(1, 100);
    line.reset();
    line.presence();
    line.bytes({0xCC});
    line.hold(0, 200); // Over the 120 us of a 0, under the 480 us of a reset.
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(Framing, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(0)));
}

void test_slots_closer_than_60_us_are_a_timing_error() {
    Line line;
    line.hold(1, 100);
    line.reset();
    line.presence();
    for (unsigned i = 0; i < 8; ++i) { line.hold(0, 5); line.hold(1, 10); } // Overdrive spacing: 15 us a slot.
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(SyncError, result.event(0).flags);
    decode(closed({0xCC})); // 70 us a slot.
    TEST_ASSERT_BITS_LOW(SyncError, result.event(0).flags);
}

void test_slots_after_the_last_byte_are_kept_as_bits() {
    Line line;
    line.hold(1, 100);
    line.transaction({0xCC, 0x44});
    line.bit(1); line.bit(0); line.bit(1); // Read slots: no whole byte.
    line.hold(1, 100);
    line.transaction({0xCC});
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_UINT8(1, e.count);
    TEST_ASSERT_EQUAL_HEX8(0x44, *result.pool(e.payload));
    TEST_ASSERT_EQUAL_UINT(3, OneWireDecoder::spareBits(e));
    TEST_ASSERT_EQUAL_HEX8(0x05, OneWireDecoder::spareValue(e)); // The first in bit 0.
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

void test_slots_before_the_first_reset_are_a_fragment() {
    Line line;
    line.hold(1, 100);
    line.bytes({0x12});
    line.hold(1, 100);
    const uint32_t reset = line.points();
    line.transaction({0xCC});
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(OneWireFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT32(100, result.event(0).first);
    TEST_ASSERT_TRUE(result.event(0).last <= reset);
    TEST_ASSERT_EQUAL_HEX8(OneWireTransaction, result.event(1).kind);
    TEST_ASSERT_EQUAL_UINT32(reset, result.event(1).first);
}

void test_record_edges() {
    Line begins; // Low from the first point: the reset may be longer.
    begins.hold(0, 490);
    begins.presence();
    begins.bytes({0xCC});
    begins.hold(1, 100);
    decode(begins);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(OneWireTransaction, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(Note, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(0)));

    Line waiting; // The record ends 100 us after the reset: the answer may still come.
    waiting.hold(1, 100);
    waiting.reset();
    waiting.hold(1, 100);
    decode(waiting);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(NoAck, result.event(0).flags);

    Line inside; // The record ends inside a slot.
    inside.hold(1, 100);
    inside.transaction({0xCC, 0x44});
    inside.hold(0, 30);
    decode(inside);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT8(1, result.event(0).count);

    Line resetting; // The record ends inside a reset.
    resetting.hold(1, 100);
    resetting.transaction({0xCC});
    resetting.hold(1, 100);
    resetting.hold(0, 490);
    decode(resetting);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_LOW(Problems | uint16_t(DecodeEvent::Open), result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(OneWireTransaction, result.event(1).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(1).flags);
    TEST_ASSERT_FALSE(OneWireDecoder::hasCommand(result.event(1)));
}

void test_sample_rate_limits() {
    decode(closed({0xCC, 0x44}, 5)); // 200 kS/s: 15 us are three points.
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_HIGH(FsLow, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(0xCC, OneWireDecoder::command(result.event(0))); // On clean edges it still reads.
    TEST_ASSERT_EQUAL_HEX8(0x44, *result.pool(result.event(0).payload));
    decode(closed({0xCC, 0x44})); // 1 MS/s: fifteen.
    TEST_ASSERT_BITS_LOW(FsLow, result.event(0).flags);
    OneWireDecoder decoder;
    TEST_ASSERT_FALSE(decoder.configure(Rational{50000, 1})); // 15 us under two points.
    TEST_ASSERT_FALSE(decoder.configure(Rational{0, 1}));
}

// What the table, Detail, the annotation strip and Save CSV make of a transaction.
void test_table_and_csv_texts() {
    decode(closed({0x33, Rom[0], Rom[1], Rom[2], Rom[3], Rom[4], Rom[5], Rom[6], Rom[7]}));
    result.status = DecodeStatus::Done;
    result.samples = result.processed = 8000;
    Settings settings;
    settings.protocol = Protocol::OneWire;
    settings.channel = 1;
    TEST_ASSERT_EQUAL_UINT(2, settings.sources()); // The chosen channel is read: CH2.
    TEST_ASSERT_EQUAL_STRING("1-Wire", Protocols::name(Protocol::OneWire));
    TableText::Line text;
    TableText::row(result, 0, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, " 33 "));                  // The ROM command in the ID column.
    TEST_ASSERT_NOT_NULL(std::strstr(text, "02 1C B8 01"));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "ok"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 0, text));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "1-Wire transaction"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 5, text));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "ROM 33 Read ROM"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 6, text));
    TEST_ASSERT_EQUAL_STRING("reset 500us pres yes CRC A2 ok", text);
    char label[16];
    TableText::label(result, 0, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("33", label);
    TEST_ASSERT_EQUAL_STRING("ok", TableText::code(result, 0));
    DecodeEvent bad = result.event(0);
    bad.flags |= CheckFailed;
    TEST_ASSERT_EQUAL_STRING("CRC", TableText::code(bad));
    bad.flags = SyncError;
    TEST_ASSERT_EQUAL_STRING("TIM", TableText::code(bad));

    RecordKey key;
    key.valid = true;
    ResultSet &set = result;
    DecodeEvent first = set.event(0), second = set.event(1);
    uint8_t payload[8];
    std::memcpy(payload, set.pool(first.payload), 8);
    set.reset(key, 0, Protocol::OneWire); // The same events under a valid record key.
    set.samplesPerSecond = Rational{1000000, 1};
    set.status = DecodeStatus::Done;
    set.samples = set.processed = 8000;
    const uint16_t offset = set.reserve(8);
    std::memcpy(set.pool(offset), payload, 8);
    first.payload = offset;
    TEST_ASSERT_TRUE(set.append(first));
    second.payload = 0xFFFF; second.count = 0;
    TEST_ASSERT_TRUE(set.append(second));
    exporting::DecodeCsvStream stream;
    exporting::CsvContext context;
    context.lines[0].role = "DQ";
    context.lineCount = 1;
    TEST_ASSERT_TRUE(stream.begin(set, context)); // Every descriptor readable: its kind named, its family the protocol's.
    std::string csv;
    uint8_t chunk[64];
    for (size_t n; (n = stream.read(chunk, sizeof chunk)) != 0;) csv.append(reinterpret_cast<const char *>(chunk), n);
    TEST_ASSERT_TRUE(stream.done());
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "# protocol=onewire"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "onewire_transaction"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "02 1C B8 01 00 00 00 A2"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), ",crc8,ok,A2,A2,presence,"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_crc8_matches_the_published_check_value);
    RUN_TEST(test_transaction_with_reset_presence_and_bytes);
    RUN_TEST(test_rom_code_crc);
    RUN_TEST(test_reset_without_presence_is_no_ack);
    RUN_TEST(test_presence_outside_its_limits_is_a_timing_error);
    RUN_TEST(test_first_slot_after_the_reset);
    RUN_TEST(test_bit_value_by_the_low_time);
    RUN_TEST(test_low_between_a_slot_and_a_reset_is_framing);
    RUN_TEST(test_slots_closer_than_60_us_are_a_timing_error);
    RUN_TEST(test_slots_after_the_last_byte_are_kept_as_bits);
    RUN_TEST(test_slots_before_the_first_reset_are_a_fragment);
    RUN_TEST(test_record_edges);
    RUN_TEST(test_sample_rate_limits);
    RUN_TEST(test_table_and_csv_texts);
    return UNITY_END();
}
