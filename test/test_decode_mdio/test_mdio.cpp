// MDIO decoder (src/decode/protocols/mdio.cpp) on synthetic MDC (channel 0) and MDIO (channel 1) lines:
// 20 points a clock period, MDIO set 5 points after MDC falls and latched when it rises 10 points later.
// The example frames are TI DP83848 (SNLS266E) Figures 6-2 and 6-3.
#include "openosc/decode/export/csv_stream.hpp"
#include "openosc/decode/protocols/mdio.hpp"
#include "openosc/decode/table_text.hpp"
#include <unity.h>
#include <cstring>
#include <string>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
ResultSet result;
constexpr uint16_t Problems = uint16_t(ErrorFlags | Ambiguous | NotChecked | FsLow | Note) | uint16_t(DecodeEvent::Cut);
// Figure 6-2, read: start, op, PHY address 0Ch, register 00h (BMCR), turnaround (Z0; Z is the pullup's 1),
// data 3100h.
const char ReadFrame[] = "01" "10" "01100" "00000" "10" "0011000100000000";
// Figure 6-3, write: the same PHY and register, turnaround 10, data 0000h.
const char WriteFrame[] = "01" "01" "01100" "00000" "10" "0000000000000000";

struct Bus {
    std::vector<Transition> edges;
    uint32_t t = 1000, half = 10;
    int clock = 0, data = 1;
    void set(uint8_t channel, int level, uint32_t at) {
        int &line = channel == 0 ? clock : data;
        if (line == level) return;
        line = level;
        edges.push_back({at, uint8_t(level), channel});
    }
    // One clock period: MDIO set while MDC is low, latched at its rising edge.
    void bit(int value, uint32_t dataDelay = 5) {
        set(1, value, t + dataDelay);
        set(0, 1, t + half);
        set(0, 0, t + 2 * half);
        t += 2 * half;
    }
    void bits(const char *s) { for (; *s; ++s) bit(*s == '1'); }
    void ones(unsigned n) { for (unsigned i = 0; i < n; ++i) bit(1); }
    void pause(uint32_t points) { t += points; }
    // The index of the rising edge of the bit sent `k` bits from now.
    uint32_t rise(unsigned k) const { return t + k * 2 * half + half; }
};

void decode(const Bus &bus, uint32_t window = 1, int initialData = 1) {
    MdioDecoder decoder;
    MdioOptions o;
    o.windowPoints = window;
    TEST_ASSERT_TRUE(decoder.configure(o));
    result.reset(RecordKey{}, 0, Protocol::Mdio);
    result.samplesPerSecond = Rational{100000000, 1};
    decoder.start(result, 0);      // MDC low.
    decoder.initialLevel(1, initialData);
    decoder.feed(bus.edges.data(), unsigned(bus.edges.size()), result);
    decoder.finish(bus.t + 1000, result);
}
const DecodeEvent &only(const Bus &bus) {
    decode(bus);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    return result.event(0);
}
uint16_t word(const DecodeEvent &e) {
    TEST_ASSERT_EQUAL_UINT8(1, e.count);
    const uint8_t *p = result.pool(e.payload);
    return uint16_t(p[0] | p[1] << 8);
}
} // namespace

void setUp() {}
void tearDown() {}

void test_ti_read_frame() {
    Bus bus;
    bus.ones(32);
    const uint32_t first = bus.rise(0);
    bus.bits(ReadFrame);
    const uint32_t last = bus.t - 2 * bus.half + bus.half; // The 16th data bit's rising edge.
    bus.ones(4);
    const auto &e = only(bus);
    TEST_ASSERT_EQUAL_HEX8(MdioFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX8(0x0C, MdioDecoder::phy(e));
    TEST_ASSERT_EQUAL_HEX8(0x00, MdioDecoder::reg(e));
    TEST_ASSERT_EQUAL_UINT(MdioDecoder::Read, MdioDecoder::op(e));
    TEST_ASSERT_EQUAL_UINT(1, MdioDecoder::startBits(e));
    TEST_ASSERT_EQUAL_UINT(32, MdioDecoder::bits(e));
    TEST_ASSERT_EQUAL_UINT(32, MdioDecoder::preamble(e));
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(e));
    TEST_ASSERT_EQUAL_UINT32(first, e.first);
    TEST_ASSERT_EQUAL_UINT32(last, e.last);
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

void test_ti_write_frame() {
    Bus bus;
    bus.ones(32);
    bus.bits(WriteFrame);
    bus.ones(4);
    const auto &e = only(bus);
    TEST_ASSERT_EQUAL_UINT(MdioDecoder::Write, MdioDecoder::op(e));
    TEST_ASSERT_EQUAL_HEX8(0x0C, MdioDecoder::phy(e));
    TEST_ASSERT_EQUAL_UINT(2, MdioDecoder::turnaround(e));
    TEST_ASSERT_EQUAL_HEX16(0x0000, word(e));
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

// After the first frame one idle bit is enough (preamble suppression, 6.4.3.3); none is a framing error.
void test_frames_without_preamble() {
    Bus bus;
    bus.ones(32);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits("01" "01" "00001" "00100" "10" "1010101111001101"); // PHY 01h register 04h: ABCDh.
    bus.bits(WriteFrame); // No idle bit before it.
    bus.ones(2);
    decode(bus);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    const auto &e = result.event(1);
    TEST_ASSERT_EQUAL_HEX8(0x01, MdioDecoder::phy(e));
    TEST_ASSERT_EQUAL_HEX8(0x04, MdioDecoder::reg(e));
    TEST_ASSERT_EQUAL_HEX16(0xABCD, word(e));
    TEST_ASSERT_EQUAL_UINT(1, MdioDecoder::preamble(e));
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
    TEST_ASSERT_BITS_HIGH(Framing, result.event(2).flags);
}

// Without a full preamble, even consecutive whole frames can be misaligned.
void test_first_frame_without_preamble_is_ambiguous() {
    Bus bus;
    bus.ones(3);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(2);
    decode(bus);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_HIGH(Ambiguous, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(result.event(0)));
    TEST_ASSERT_BITS_HIGH(Ambiguous, result.event(1).flags);
    TEST_ASSERT_EQUAL_HEX16(0x0000, word(result.event(1)));
}

void test_misaligned_whole_frame_keeps_alignment_unknown() {
    Bus bus;
    bus.bits("10" "0011000100000000"); // Tail of the read at the start of the capture.
    bus.ones(1);
    bus.bits("01" "01" "00001" "00100" "10" "1010101111001101");
    bus.ones(1);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits("01" "01" "00011" "00010" "10" "0000000011111111");
    bus.ones(2);
    decode(bus);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(2, result.count());
    for (unsigned i = 0; i < result.count(); ++i) TEST_ASSERT_BITS_HIGH(Ambiguous, result.event(i).flags);
}

void test_frame_checks() {
    const struct { const char *frame; uint16_t flags; } cases[] = {
        {"01" "10" "01100" "00000" "11" "1111111111111111", NoAck},   // A read no PHY answered.
        {"01" "00" "01100" "00000" "10" "0000000000000000", Framing}, // Op code 00.
        {"01" "11" "01100" "00000" "10" "0000000000000000", Framing}, // Op code 11.
        {"01" "01" "01100" "00000" "01" "0000000000000000", Framing}, // A write turnaround of 01.
        {"00" "01" "01100" "00000" "10" "0000000000000000", Note},    // Start 00: clause 45.
    };
    for (const auto &c : cases) {
        Bus bus;
        bus.ones(32);
        bus.bits(c.frame);
        bus.ones(4);
        const auto &e = only(bus);
        TEST_ASSERT_EQUAL_HEX16(c.flags, e.flags & (ErrorFlags | Note));
        TEST_ASSERT_EQUAL_UINT(32, MdioDecoder::bits(e));
    }
}

void test_clock_pauses_end_nothing() {
    Bus bus;
    bus.ones(32);
    bus.bits("01" "10" "01100" "00000");
    bus.pause(100000); // MDC stops inside the frame.
    bus.bits("10" "0011000100000000");
    bus.pause(100000);
    bus.ones(4);
    const auto &e = only(bus);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(e));
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

void test_record_edges() {
    Bus cut; // The record ends after 19 bits of the frame.
    cut.ones(32);
    cut.bits("01" "10" "01100" "00000" "10" "001");
    const uint32_t lastRise = cut.t - cut.half; // The 19th bit's rising edge.
    const auto &e = only(cut);
    TEST_ASSERT_EQUAL_UINT32(lastRise, e.last);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, e.flags);
    TEST_ASSERT_EQUAL_UINT(19, MdioDecoder::bits(e));
    TEST_ASSERT_EQUAL_UINT8(0, e.count);

    Bus begins; // The record begins inside a frame: zeros before the first idle bit are a fragment.
    begins.bits("0000000");
    begins.ones(32);
    begins.bits(ReadFrame);
    begins.ones(2);
    decode(begins, 1, 0);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(MdioFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(result.event(1)));
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);

    // A 1 inside the cut frame reads as an idle bit (preamble suppression allows one), so a frame starts
    // after it: Ambiguous, as its start is not known. The frame after the preamble is read cleanly.
    Bus misread;
    misread.bits("0001000");
    misread.ones(32);
    misread.bits(ReadFrame);
    misread.ones(2);
    decode(misread, 1, 0);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_EQUAL_HEX8(MdioFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(Ambiguous, result.event(1).flags);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(result.event(2)));
    TEST_ASSERT_BITS_LOW(Problems, result.event(2).flags);
}

// An MDIO edge in the window of a rising MDC edge (within the window points, both ends counted): its
// order is not known.
void test_data_edge_at_the_latch_is_ambiguous() {
    Bus bus;
    bus.ones(32);
    bus.bits("01" "10" "01100" "00000" "10" "0011000");
    bus.bit(1, 8); // MDIO changes two points before MDC rises.
    bus.bits("00000000");
    bus.ones(2);
    decode(bus, 3);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(Ambiguous, result.event(0).flags);
    decode(bus, 1); // With a window of one point, two points apart are in order.
    TEST_ASSERT_BITS_LOW(Ambiguous, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(result.event(0)));
}

void test_fast_clock_is_fs_low() {
    Bus bus;
    bus.half = 2; // A half period of 2 points.
    bus.ones(32);
    for (const char *c = ReadFrame; *c; ++c) bus.bit(*c == '1', 1);
    bus.ones(2);
    const auto &e = only(bus);
    TEST_ASSERT_BITS_HIGH(FsLow, e.flags);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(e)); // On clean edges it still reads.

    Bus middle; // The usual clock, then a fast stretch inside the frame.
    middle.ones(32);
    middle.bits("01" "10" "01100" "00000" "10");
    middle.half = 2;
    middle.bits("00110001");
    middle.half = 10;
    middle.bits("00000000");
    middle.ones(2);
    const auto &m = only(middle);
    TEST_ASSERT_BITS_HIGH(FsLow, m.flags);
    TEST_ASSERT_EQUAL_HEX16(0x3100, word(m));
}

// What the table, Detail, the strip and Save CSV make of a frame.
// The CSV of the result's first event, under a valid record key.
std::string csvOfFirst(uint32_t samples) {
    RecordKey key;
    key.valid = true;
    DecodeEvent first = result.event(0);
    uint8_t data[2];
    std::memcpy(data, result.pool(first.payload), 2);
    result.reset(key, 0, Protocol::Mdio);
    result.samplesPerSecond = Rational{100000000, 1};
    result.status = DecodeStatus::Done;
    result.samples = result.processed = samples;
    first.payload = result.reserve(2);
    std::memcpy(result.pool(first.payload), data, 2);
    TEST_ASSERT_TRUE(result.append(first));
    exporting::DecodeCsvStream stream;
    exporting::CsvContext context;
    context.lines[0].role = "MDC";
    context.lines[1].role = "MDIO"; context.lines[1].channel = 1;
    context.lineCount = 2;
    TEST_ASSERT_TRUE(stream.begin(result, context));
    std::string csv;
    uint8_t chunk[64];
    for (size_t n; (n = stream.read(chunk, sizeof chunk)) != 0;) csv.append(reinterpret_cast<const char *>(chunk), n);
    const size_t row = csv.find("mdio_frame");
    TEST_ASSERT_TRUE(row != std::string::npos);
    return csv.substr(row);
}

// Read and write are clause 22's op codes 10 and 01. A clause 45 frame (start 00: its op codes 00
// address, 01 write, 10 and 11 reads) and a clause 22 frame with op code 00 or 11 get neither R nor W,
// and no ack: the turnaround of a clause 45 read is not checked.
void test_clause_45_and_bad_op_codes_are_not_read_or_write() {
    const char *frames[] = {
        "00" "11" "01100" "00000" "10" "0011000100000000", // Clause 45 read.
        "00" "10" "01100" "00000" "11" "1111111111111111", // Clause 45 read-increment, no answer.
        "00" "00" "01100" "00000" "10" "0011000100000000", // Clause 45 address.
        "01" "11" "01100" "00000" "10" "0011000100000000", // Clause 22, op code 11.
    };
    for (const char *frame : frames) {
        Bus bus;
        bus.ones(32);
        bus.bits(frame);
        bus.ones(2);
        decode(bus);
        TEST_ASSERT_EQUAL_UINT(1, result.count());
        TEST_ASSERT_EQUAL_CHAR(0, MdioDecoder::direction(result.event(0)));
        result.status = DecodeStatus::Done;
        result.samples = result.processed = bus.t + 1000;
        TableText::Line text;
        TableText::row(result, 0, TableText::unit(result), false, text);
        TEST_ASSERT_NOT_NULL(std::strstr(text, " 0C   ?00 "));
        char label[16];
        TableText::label(result, 0, label, sizeof label);
        TEST_ASSERT_EQUAL_STRING(result.event(0).flags & Framing ? "FRM" : "0C:?00", label); // An error shows its code.
        Settings settings;
        settings.protocol = Protocol::Mdio;
        TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 5, text));
        TEST_ASSERT_EQUAL_STRING("PHY 0C reg 00 op?  MDC CH1", text);
        const std::string row = csvOfFirst(bus.t + 1000);
        TEST_ASSERT_TRUE(row.find(",0C,5,,,16,1,") != std::string::npos);
        TEST_ASSERT_TRUE(row.find(",ack,") == std::string::npos);
        TEST_ASSERT_TRUE(row.find(",no_response,") == std::string::npos);
    }
    Bus bus; // Clause 22 read and write.
    bus.ones(32);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(2);
    decode(bus);
    TEST_ASSERT_EQUAL_CHAR('R', MdioDecoder::direction(result.event(0)));
    TEST_ASSERT_EQUAL_CHAR('W', MdioDecoder::direction(result.event(1)));
}

void test_table_and_csv_texts() {
    Settings settings;
    settings.protocol = Protocol::Mdio;
    TEST_ASSERT_EQUAL_UINT(3, settings.sources()); // MDC and MDIO: both channels.
    TEST_ASSERT_EQUAL_STRING("MDIO", Protocols::name(Protocol::Mdio));
    Bus bus;
    bus.ones(32);
    bus.bits(ReadFrame);
    bus.ones(1);
    bus.bits(WriteFrame);
    bus.ones(2);
    decode(bus);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    result.status = DecodeStatus::Done;
    result.samples = result.processed = bus.t + 1000;
    TableText::Line text;
    TableText::row(result, 0, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, " 0C   R00 3100")); // PHY, then read, register and data.
    TEST_ASSERT_NOT_NULL(std::strstr(text, "ok"));
    TableText::row(result, 1, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, "W00 0000"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 0, text));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "MDIO frame"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 5, text));
    TEST_ASSERT_EQUAL_STRING("PHY 0C reg 00 read  MDC CH1", text);
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 6, text));
    TEST_ASSERT_EQUAL_STRING("ST 01 OP 10 TA 10 pre 32", text);
    char label[16];
    TableText::label(result, 0, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("0C:R00", label);
    DecodeEvent bad = result.event(0);
    bad.flags = NoAck;
    TEST_ASSERT_EQUAL_STRING("NAK", TableText::code(bad));

    RecordKey key;
    key.valid = true;
    DecodeEvent first = result.event(0);
    uint8_t data[2];
    std::memcpy(data, result.pool(first.payload), 2);
    result.reset(key, 0, Protocol::Mdio); // The same frame under a valid record key.
    result.samplesPerSecond = Rational{100000000, 1};
    result.status = DecodeStatus::Done;
    result.samples = result.processed = bus.t + 1000;
    first.payload = result.reserve(2);
    std::memcpy(result.pool(first.payload), data, 2);
    TEST_ASSERT_TRUE(result.append(first));
    exporting::DecodeCsvStream stream;
    exporting::CsvContext context;
    context.lines[0].role = "MDC";
    context.lines[1].role = "MDIO"; context.lines[1].channel = 1;
    context.lineCount = 2;
    TEST_ASSERT_TRUE(stream.begin(result, context)); // The descriptor readable: its kind named, its family the protocol's.
    std::string csv;
    uint8_t chunk[64];
    for (size_t n; (n = stream.read(chunk, sizeof chunk)) != 0;) csv.append(reinterpret_cast<const char *>(chunk), n);
    TEST_ASSERT_TRUE(stream.done());
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "# protocol=mdio\r\n"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "mdio_frame"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), ",0C,5,,R,16,1,3100,"));
    const char *row = std::strstr(csv.c_str(), "mdio_frame"); // The event's row, past the header's column names.
    TEST_ASSERT_NOT_NULL(row);
    TEST_ASSERT_NOT_NULL(std::strstr(row, ",ack,"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_ti_read_frame);
    RUN_TEST(test_ti_write_frame);
    RUN_TEST(test_frames_without_preamble);
    RUN_TEST(test_first_frame_without_preamble_is_ambiguous);
    RUN_TEST(test_misaligned_whole_frame_keeps_alignment_unknown);
    RUN_TEST(test_frame_checks);
    RUN_TEST(test_clock_pauses_end_nothing);
    RUN_TEST(test_record_edges);
    RUN_TEST(test_data_edge_at_the_latch_is_ambiguous);
    RUN_TEST(test_fast_clock_is_fs_low);
    RUN_TEST(test_clause_45_and_bad_op_codes_are_not_read_or_write);
    RUN_TEST(test_table_and_csv_texts);
    return UNITY_END();
}
