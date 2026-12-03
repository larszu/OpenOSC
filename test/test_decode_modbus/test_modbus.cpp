// Modbus RTU decoder (src/decode/protocols/modbus.cpp) on a synthetic line, MARK = 1: 384 kS/s at
// 19200 Bd, 20 points a bit, 8E1 (220 points a character: t1.5 is 330 points, t3.5 is 770).
#include "openosc/decode/export/csv_stream.hpp"
#include "openosc/decode/protocols/modbus.hpp"
#include "openosc/decode/table_text.hpp"
#include <unity.h>
#include <cstring>
#include <string>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
constexpr uint32_t Bit = 20, Char = 11 * Bit;
ResultSet result;
using Bytes = std::vector<uint8_t>;
constexpr uint16_t Problems = uint16_t(ErrorFlags | NotChecked | FsLow | Note) | uint16_t(DecodeEvent::Cut);
// Read Holding Registers from slave 17, three registers from 006Bh, with its CRC 8776h (low byte first).
const Bytes Request = {0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76, 0x87};

// The test's own CRC: the register from FFFFh, each byte XORed in, eight shifts right with A001h.
uint16_t crc(const Bytes &bytes) {
    uint16_t value = 0xFFFF;
    for (const uint8_t byte : bytes) {
        value ^= byte;
        for (unsigned i = 0; i < 8; ++i) value = uint16_t(value & 1u ? (value >> 1) ^ 0xA001u : value >> 1);
    }
    return value;
}
Bytes withCrc(Bytes bytes) {
    const uint16_t value = crc(bytes);
    bytes.push_back(uint8_t(value));
    bytes.push_back(uint8_t(value >> 8));
    return bytes;
}

struct Line {
    std::vector<uint8_t> levels;
    uint32_t bit = Bit;
    bool parity = true; // Even parity and one stop bit, else no parity and two.
    void hold(int level, uint32_t points) { levels.insert(levels.end(), points, uint8_t(level)); }
    void idle(uint32_t characters = 4) { hold(1, characters * 11 * bit); }
    // `last`: the level of the character's last bit (the stop bit, or the second of two).
    void character(uint8_t value, int parityFlip = 0, int last = 1) {
        hold(0, bit);
        unsigned ones = 0;
        for (unsigned i = 0; i < 8; ++i) { hold((value >> i) & 1, bit); ones += (value >> i) & 1; }
        hold(parity ? int(ones & 1) ^ parityFlip : 1, bit);
        hold(last, bit);
    }
    void frame(const Bytes &bytes) { for (const uint8_t byte : bytes) character(byte); }
    uint32_t points() const { return uint32_t(levels.size()); }
    std::vector<Transition> transitions(bool inverted) const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, uint8_t(levels[i] ^ uint8_t(inverted)), 0});
        return out;
    }
};

ModbusOptions options() { return ModbusOptions{}; } // 19200 Bd, even parity, one stop bit.
void decode(const Line &line, const ModbusOptions &o = options(), const Rational &fs = Rational{384000, 1}) {
    ModbusDecoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(o, fs));
    result.reset(RecordKey{}, 0, Protocol::Modbus);
    result.samplesPerSecond = fs;
    decoder.start(result, line.levels.front() ^ int(o.inverted));
    const auto t = line.transitions(o.inverted);
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}
// One frame with four characters of idle on both sides.
Line one(const Bytes &bytes) {
    Line line;
    line.idle();
    line.frame(bytes);
    line.idle();
    return line;
}
void assertRequest(const DecodeEvent &e) {
    const uint8_t pdu[] = {0x03, 0x00, 0x6B, 0x00, 0x03};
    TEST_ASSERT_EQUAL_HEX8(ModbusFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX8(0x11, ModbusDecoder::address(e));
    TEST_ASSERT_EQUAL_UINT8(5, e.count); // The function code and its data.
    TEST_ASSERT_EQUAL_HEX8_ARRAY(pdu, result.pool(e.payload), 5);
    TEST_ASSERT_TRUE(ModbusDecoder::crcChecked(e));
    TEST_ASSERT_EQUAL_HEX16(0x8776, ModbusDecoder::crcReceived(e));
    TEST_ASSERT_EQUAL_HEX16(0x8776, ModbusDecoder::crcCalculated(e));
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}
} // namespace

void setUp() {}
void tearDown() {}

// The CRC catalogue's check value of CRC-16/MODBUS: the ASCII digits "123456789" give 4B37h.
void test_crc16_matches_the_published_check_value() {
    uint16_t value = 0xFFFF;
    for (const char c : {'1', '2', '3', '4', '5', '6', '7', '8', '9'}) value = ModbusDecoder::crc16(value, uint8_t(c));
    TEST_ASSERT_EQUAL_HEX16(0x4B37, value);
    TEST_ASSERT_EQUAL_HEX16(0x4B37, crc({'1', '2', '3', '4', '5', '6', '7', '8', '9'})); // The test's own.
    TEST_ASSERT_EQUAL_HEX16(0x8776, crc({0x11, 0x03, 0x00, 0x6B, 0x00, 0x03}));
}

void test_frame_with_address_pdu_and_crc() {
    decode(one(Request));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    assertRequest(result.event(0));
    TEST_ASSERT_EQUAL_UINT32(4 * Char, result.event(0).first);  // The first START.
    TEST_ASSERT_EQUAL_UINT32(12 * Char, result.event(0).last);  // The end of the last stop bit.
}

void test_inverted_line_and_no_parity_with_two_stop_bits() {
    ModbusOptions o = options();
    o.inverted = true;
    decode(one(Request), o);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    assertRequest(result.event(0));

    Line line;
    line.parity = false;
    line.idle();
    line.frame(Request);
    line.idle();
    o = options();
    o.parity = Parity::None; o.stopHalfBits = 4;
    decode(line, o);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    assertRequest(result.event(0));

    Line second; // The second stop bit is checked too.
    second.parity = false;
    second.idle();
    second.frame({0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76});
    second.character(0x87, 0, 0);
    second.idle();
    decode(second, o);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(Framing, result.event(0).flags);
}

// 3.5 character times of silence end a frame; less keeps it open, and more than 1.5 is a timing error.
void test_silent_intervals() {
    const struct { uint32_t gap; unsigned frames; bool timing; } cases[] = {
        {0, 1, false}, {Char * 3 / 2, 1, false}, {Char * 3 / 2 + 2, 1, true}, {Char * 3, 1, true},
        {Char * 7 / 2 - 2, 1, true}, {Char * 7 / 2, 2, false}, {Char * 5, 2, false}};
    for (const auto &c : cases) {
        Line line;
        line.idle();
        line.frame({0x11, 0x03, 0x00, 0x6B});
        line.hold(1, c.gap);
        line.frame({0x00, 0x03, 0x76, 0x87});
        line.idle();
        decode(line);
        TEST_ASSERT_EQUAL_UINT(c.frames, result.count());
        TEST_ASSERT_EQUAL(c.timing, (result.event(0).flags & SyncError) != 0);
        if (c.frames == 1) { // The gap changes no byte: the same frame, its CRC right.
            TEST_ASSERT_EQUAL_UINT8(5, result.event(0).count);
            TEST_ASSERT_BITS_LOW(CheckFailed | NotChecked, result.event(0).flags);
        }
    }
}

// Above 19200 Bd the two times are fixed: 750 us and 1.750 ms, whatever the character time.
void test_fixed_times_above_19200_baud() {
    ModbusOptions o = options();
    o.baud = 115200;
    const Rational fs{1152000, 1}; // Ten points a bit: a character is 110 points, 1 ms is 1152.
    const struct { uint32_t gap; unsigned frames; bool timing; } cases[] = {
        {385, 1, false},  // 3.5 characters at this rate, under 750 us (864 points).
        {1152, 1, true},  // 1 ms: over 750 us, under 1.750 ms (2016 points).
        {2016, 2, false}};
    for (const auto &c : cases) {
        Line line;
        line.bit = 10;
        line.hold(1, 3000);
        line.frame({0x11, 0x03, 0x00, 0x6B});
        line.hold(1, c.gap);
        line.frame({0x00, 0x03, 0x76, 0x87});
        line.hold(1, 3000);
        decode(line, o, fs);
        TEST_ASSERT_EQUAL_UINT(c.frames, result.count());
        TEST_ASSERT_EQUAL(c.timing, (result.event(0).flags & SyncError) != 0);
    }
}

void test_wrong_crc_parity_and_stop_bit() {
    Bytes bad = Request;
    bad[7] ^= 0x01;
    decode(one(bad));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX16(0x8676, ModbusDecoder::crcReceived(result.event(0)));
    TEST_ASSERT_EQUAL_HEX16(0x8776, ModbusDecoder::crcCalculated(result.event(0)));

    Line parity;
    parity.idle();
    parity.frame({0x11, 0x03, 0x00});
    parity.character(0x6B, 1); // Its parity bit the other way.
    parity.frame({0x00, 0x03, 0x76, 0x87});
    parity.idle();
    decode(parity);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(ParityError, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(CheckFailed | Framing, result.event(0).flags); // The byte itself was right.

    Line stop;
    stop.idle();
    stop.frame({0x11, 0x03, 0x00});
    stop.character(0x6B, 0, 0); // A stop bit at space.
    stop.frame({0x00, 0x03, 0x76, 0x87});
    stop.idle();
    decode(stop);
    TEST_ASSERT_TRUE(result.count() >= 1);
    TEST_ASSERT_BITS_HIGH(Framing, result.event(0).flags);
}

void test_exception_response_is_noted() {
    decode(one(withCrc({0x11, 0x83, 0x02}))); // Function 03 with its top bit set, exception code 02.
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_BITS_HIGH(Note, e.flags);
    TEST_ASSERT_BITS_LOW(ErrorFlags | NotChecked, e.flags);
    TEST_ASSERT_EQUAL_UINT8(2, e.count);
    TEST_ASSERT_EQUAL_HEX8(0x83, result.pool(e.payload)[0]);
    TEST_ASSERT_EQUAL_HEX8(0x02, result.pool(e.payload)[1]);
}

void test_frame_lengths() {
    decode(one({0x11, 0x03, 0x00})); // Fewer than address, function and CRC.
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(Framing | NotChecked, result.event(0).flags);
    TEST_ASSERT_FALSE(ModbusDecoder::crcChecked(result.event(0)));
    TEST_ASSERT_EQUAL_HEX8(0x11, ModbusDecoder::address(result.event(0)));
    TEST_ASSERT_EQUAL_UINT8(2, result.event(0).count); // Every byte after the address is shown.

    Bytes longest = {0x11, 0x10};
    for (unsigned i = 0; i < 252; ++i) longest.push_back(uint8_t(i));
    decode(one(withCrc(longest))); // 256 bytes: the largest frame.
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_UINT8(253, result.event(0).count);
    TEST_ASSERT_EQUAL_HEX8(251, result.pool(result.event(0).payload)[252]);
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);

    longest.push_back(0xEE);
    decode(one(withCrc(longest))); // 257 bytes.
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(Framing, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT8(253, result.event(0).count);
}

// More than 65535 characters with no silent interval: one frame, too long, that stays open to the
// end. Its counters stop rather than wrap, so no second frame starts mid-stream and no data byte is
// taken for the address or (0x83 here) for an exception function code.
void test_endless_frame_does_not_wrap() {
    Line line;
    line.idle();
    line.character(0x11);
    line.character(0x03);
    for (unsigned i = 0; i < 65540; ++i) line.character(0x83);
    line.idle();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const DecodeEvent &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(ModbusFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX8(0x11, ModbusDecoder::address(e));
    TEST_ASSERT_EQUAL_HEX8(0x03, result.pool(e.payload)[0]);
    TEST_ASSERT_EQUAL_UINT8(253, e.count);
    TEST_ASSERT_BITS_HIGH(Framing, e.flags);
    TEST_ASSERT_BITS_LOW(Note, e.flags);
    TEST_ASSERT_EQUAL_UINT32(line.points() - 4 * Char, e.last); // The end of the last stop bit.
}

void test_record_edges() {
    Line cut; // The record ends 1.5 characters after the last byte: more may follow.
    cut.idle();
    cut.frame(Request);
    cut.hold(1, Char * 3 / 2);
    decode(cut);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(uint16_t(DecodeEvent::Cut) | uint16_t(NotChecked), result.event(0).flags);
    TEST_ASSERT_BITS_LOW(CheckFailed, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT8(7, result.event(0).count); // No byte is known to be the CRC: all are data.
    TEST_ASSERT_FALSE(ModbusDecoder::crcChecked(result.event(0)));

    Line space; // Time held at space after a broken stop bit cannot establish a silent interval.
    space.idle();
    space.frame({0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76});
    space.character(0x87, 0, 0);
    space.hold(0, 4 * Char);
    space.hold(1, 2 * Bit);
    decode(space);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(Framing | NotChecked | uint16_t(DecodeEvent::Cut), result.event(0).flags);
    TEST_ASSERT_FALSE(ModbusDecoder::crcChecked(result.event(0)));

    Line inside; // The record ends inside a character.
    inside.idle();
    inside.frame({0x11, 0x03, 0x00});
    inside.hold(0, 3 * Bit);
    decode(inside);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT8(2, result.event(0).count);

    Line begins; // The record begins inside a frame: no 3.5 characters of idle before these bytes.
    begins.hold(1, Char);
    begins.frame({0x00, 0x03, 0x76, 0x87});
    begins.idle();
    const uint32_t second = begins.points();
    begins.frame(Request);
    begins.idle();
    decode(begins);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(ModbusFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT32(Char, result.event(0).first);
    TEST_ASSERT_EQUAL_UINT32(second, result.event(1).first);
    assertRequest(result.event(1));
}

void test_sample_rate_and_options() {
    Line line;
    line.bit = 4; // 76.8 kS/s: four points a bit.
    line.hold(1, 4 * 11 * 4);
    line.frame(Request);
    line.hold(1, 4 * 11 * 4);
    decode(line, options(), Rational{76800, 1});
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(FsLow, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT8(5, result.event(0).count); // On clean edges it still reads.
    ModbusDecoder decoder;
    TEST_ASSERT_FALSE(decoder.configure(options(), Rational{19200, 1})); // One point a bit.
    ModbusOptions o = options();
    o.baud = 0;
    TEST_ASSERT_FALSE(decoder.configure(o, Rational{384000, 1}));
    o = options();
    o.stopHalfBits = 1;
    TEST_ASSERT_FALSE(decoder.configure(o, Rational{384000, 1}));
}

// What the table, Detail, the annotation strip and Save CSV make of a frame.
void test_table_and_csv_texts() {
    Settings settings;
    settings.protocol = Protocol::Modbus;
    TEST_ASSERT_EQUAL_UINT(3, settings.sources()); // The RS-485 pair by default: both channels.
    settings.rs485.source = Rs485Source::Receiver; settings.channel = 1;
    TEST_ASSERT_EQUAL_UINT(2, settings.sources());
    TEST_ASSERT_TRUE(settings.needsDc());
    settings.rs485.inverted = 1;
    TEST_ASSERT_TRUE(settings.uartInverted());
    settings.uart.baud = 19200; settings.uart.parity = 1;
    TEST_ASSERT_EQUAL_STRING("Modbus RTU", Protocols::name(Protocol::Modbus));

    Line line;
    line.idle();
    line.frame(Request);
    line.idle();
    line.frame(withCrc({0x11, 0x83, 0x02}));
    line.idle();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    result.status = DecodeStatus::Done;
    result.samples = result.processed = line.points();
    TableText::Line text;
    TableText::row(result, 0, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, " 11 "));           // The address in the ID column.
    TEST_ASSERT_NOT_NULL(std::strstr(text, "03 00 6B 00 03")); // The PDU.
    TEST_ASSERT_NOT_NULL(std::strstr(text, "ok"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 0, text));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "Modbus frame"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 5, text));
    TEST_ASSERT_EQUAL_STRING("addr 17 fn 03 Read Holding Registers", text);
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 6, text));
    TEST_ASSERT_EQUAL_STRING("CRC rx 8776 calc 8776 19200 bd 8E1", text);
    TEST_ASSERT_TRUE(TableText::detail(result, 1, settings, 5, text));
    TEST_ASSERT_EQUAL_STRING("addr 17 fn 03 exception 02", text);
    TEST_ASSERT_EQUAL_STRING("EXC", TableText::code(result, 1));
    TEST_ASSERT_EQUAL_STRING("ok", TableText::code(result, 0));
    char label[16];
    TableText::label(result, 0, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("11 F03", label);
    DecodeEvent bad = result.event(0);
    bad.flags = CheckFailed;
    TEST_ASSERT_EQUAL_STRING("CRC", TableText::code(bad));
    bad.flags = SyncError;
    TEST_ASSERT_EQUAL_STRING("TIM", TableText::code(bad));
    bad.flags = Framing;
    TEST_ASSERT_EQUAL_STRING("FE", TableText::code(bad));

    RecordKey key;
    key.valid = true;
    DecodeEvent first = result.event(0);
    uint8_t pdu[5];
    std::memcpy(pdu, result.pool(first.payload), 5);
    result.reset(key, 0, Protocol::Modbus); // The same frame under a valid record key.
    result.samplesPerSecond = Rational{384000, 1};
    result.status = DecodeStatus::Done;
    result.samples = result.processed = line.points();
    first.payload = result.reserve(5);
    std::memcpy(result.pool(first.payload), pdu, 5);
    TEST_ASSERT_TRUE(result.append(first));
    exporting::DecodeCsvStream stream;
    exporting::CsvContext context;
    context.lines[0].role = "RO";
    context.lineCount = 1;
    TEST_ASSERT_TRUE(stream.begin(result, context)); // The descriptor readable: its kind named, its family the protocol's.
    std::string csv;
    uint8_t chunk[64];
    for (size_t n; (n = stream.read(chunk, sizeof chunk)) != 0;) csv.append(reinterpret_cast<const char *>(chunk), n);
    TEST_ASSERT_TRUE(stream.done());
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "# protocol=modbus"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "modbus_frame"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), ",11,8,"));              // id_hex, id_bits.
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "03 00 6B 00 03"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), ",crc16,ok,8776,8776,"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_crc16_matches_the_published_check_value);
    RUN_TEST(test_frame_with_address_pdu_and_crc);
    RUN_TEST(test_inverted_line_and_no_parity_with_two_stop_bits);
    RUN_TEST(test_silent_intervals);
    RUN_TEST(test_fixed_times_above_19200_baud);
    RUN_TEST(test_wrong_crc_parity_and_stop_bit);
    RUN_TEST(test_exception_response_is_noted);
    RUN_TEST(test_frame_lengths);
    RUN_TEST(test_endless_frame_does_not_wrap);
    RUN_TEST(test_record_edges);
    RUN_TEST(test_sample_rate_and_options);
    RUN_TEST(test_table_and_csv_texts);
    return UNITY_END();
}
