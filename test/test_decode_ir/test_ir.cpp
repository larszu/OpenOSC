// IR remote decoder, NEC format (src/decode/protocols/ir.cpp), on a synthetic receiver output: idle
// high, low during a burst. 1 MS/s: a point a microsecond. A frame here is a 9 ms leader burst, 4.5 ms
// of space, 32 bits of a 560 us burst and a distance of 1125 us (0) or 2250 us (1), and a 560 us tail.
#include "openosc/decode/export/csv_stream.hpp"
#include "openosc/decode/protocols/ir.hpp"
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
constexpr uint16_t Problems = uint16_t(ErrorFlags | NotChecked | FsLow | Note) | uint16_t(DecodeEvent::Cut);
// TI SLAA644B, Figure 13: the example frame's 32 bits as sent, each byte LSB first: A8 57 6D 92.
const char TiBits[] = "00010101111010101011011001001001";
// Vishay 80071: "the transmission of the address word ... is performed by sending the bits".
const char VishayBits[] = "00110111110010000001101011100101";

struct Line {
    std::vector<uint8_t> levels;
    uint32_t unit = 1; // Microseconds a point.
    void hold(int level, uint32_t us) { levels.insert(levels.end(), us / unit, uint8_t(level)); }
    void burst(uint32_t us = 560) { hold(0, us); }
    void space(uint32_t us) { hold(1, us); }
    void bit(int value, uint32_t burstUs = 560) { burst(burstUs); space((value ? 2250u : 1125u) - burstUs); } // burstUs < the distance.
    void leader(uint32_t burstUs = 9000, uint32_t spaceUs = 4500) { burst(burstUs); space(spaceUs); }
    void bits(const char *sent) { for (const char *c = sent; *c; ++c) bit(*c == '1'); }
    void bytes(std::initializer_list<uint8_t> values) { for (const uint8_t v : values) for (unsigned i = 0; i < 8; ++i) bit((v >> i) & 1); }
    void frame(std::initializer_list<uint8_t> values) { leader(); bytes(values); burst(); }
    void repeat() { leader(9000, 2250); burst(); }
    uint32_t points() const { return uint32_t(levels.size()); }
    std::vector<Transition> transitions() const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, levels[i], 0});
        return out;
    }
};

void decode(const Line &line) {
    IrDecoder decoder;
    const Rational fs{1000000 / line.unit, 1};
    TEST_ASSERT_TRUE(decoder.configure(fs));
    result.reset(RecordKey{}, 0, Protocol::Ir);
    result.samplesPerSecond = fs;
    decoder.start(result, line.levels.front());
    const auto t = line.transitions();
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}
// A frame between idle stretches: its one event.
const DecodeEvent &only(const Line &line) {
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    return result.event(0);
}
Line framed(std::initializer_list<uint8_t> values) {
    Line line;
    line.space(20000);
    line.frame(values);
    line.space(20000);
    return line;
}
void assertBytes(const DecodeEvent &e, std::initializer_list<uint8_t> values) {
    TEST_ASSERT_EQUAL_UINT8(values.size(), e.count);
    unsigned k = 0;
    for (const uint8_t v : values) TEST_ASSERT_EQUAL_HEX8(v, result.pool(e.payload)[k++]);
}
} // namespace

void setUp() {}
void tearDown() {}

void test_ti_example_frame() {
    Line line;
    line.space(20000);
    line.leader();
    line.bits(TiBits);
    line.burst();
    const uint32_t end = line.points();
    line.space(20000);
    const auto &e = only(line);
    TEST_ASSERT_EQUAL_HEX8(IrNecFrame, e.kind);
    assertBytes(e, {0xA8, 0x57, 0x6D, 0x92});
    TEST_ASSERT_EQUAL_HEX8(0xA8, IrDecoder::address(e));
    TEST_ASSERT_EQUAL_HEX8(0x6D, IrDecoder::command(e));
    TEST_ASSERT_EQUAL_UINT(32, IrDecoder::bits(e));
    TEST_ASSERT_EQUAL_UINT32(20000, e.first); // The leader's first point.
    TEST_ASSERT_EQUAL_UINT32(end, e.last);    // The end of the tail burst.
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

// Both inverse pairs hold however the bits are read: this checks the layout, TI's figure the bit order.
void test_vishay_example_bits() {
    Line line;
    line.space(20000);
    line.leader();
    line.bits(VishayBits);
    line.burst();
    line.space(20000);
    const auto &e = only(line);
    assertBytes(e, {0xEC, 0x13, 0x58, 0xA7});
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

void test_frame_then_repeat_frames() {
    Line line;
    line.space(20000);
    line.frame({0x00, 0xFF, 0x45, 0xBA});
    line.space(40000);
    line.repeat();
    line.space(96000);
    line.repeat();
    line.space(20000);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_EQUAL_HEX8(IrNecFrame, result.event(0).kind);
    TEST_ASSERT_EQUAL_HEX8(0x45, IrDecoder::command(result.event(0)));
    for (unsigned i = 1; i < 3; ++i) {
        const auto &e = result.event(i);
        TEST_ASSERT_EQUAL_HEX8(IrNecRepeat, e.kind);
        TEST_ASSERT_EQUAL_UINT8(0, e.count);
        TEST_ASSERT_EQUAL_UINT32(9000 + 2250 + 560, e.last - e.first);
        TEST_ASSERT_BITS_LOW(Problems, e.flags);
    }
}

void test_inverse_checks() {
    const Line badLine = framed({0x00, 0xFF, 0x45, 0xBB}); // The command's inverse is wrong.
    const auto &bad = only(badLine);
    TEST_ASSERT_BITS_HIGH(CheckFailed, bad.flags);
    TEST_ASSERT_BITS_LOW(Note, bad.flags);
    const Line wideLine = framed({0x04, 0x10, 0x45, 0xBA}); // A 16-bit address: no error, both bytes shown.
    const auto &wide = only(wideLine);
    TEST_ASSERT_BITS_HIGH(Note, wide.flags);
    TEST_ASSERT_BITS_LOW(ErrorFlags, wide.flags);
    assertBytes(wide, {0x04, 0x10, 0x45, 0xBA});
    TEST_ASSERT_EQUAL_UINT(16, IrDecoder::addressBits(wide));
    TEST_ASSERT_EQUAL_HEX16(0x1004, IrDecoder::address(wide));
    char label[16];
    TableText::label(result, 0, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("1004:45", label);
}

// The distance decides at 1.6875 ms. The individual nominal distances have a tolerance of 25%.
void test_bit_distance() {
    const struct { uint32_t distance; int one; bool timing; } cases[] = {
        {1125, 0, false}, {1406, 0, false}, {1430, 0, true}, {1680, 0, true}, {1700, 1, false},
        {2250, 1, false}, {2800, 1, false},
        {850, 0, false}, {800, 0, true}};
    for (const auto &c : cases) {
        Line line;
        line.space(20000);
        line.leader();
        line.bytes({0x00, 0xFF});
        for (unsigned i = 0; i < 16; ++i) { line.burst(); line.space(c.distance - 560); } // Command and its inverse alike.
        line.burst();
        line.space(20000);
        const auto &e = only(line);
        TEST_ASSERT_EQUAL_UINT(32, IrDecoder::bits(e));
        TEST_ASSERT_EQUAL_HEX8(c.one ? 0xFF : 0x00, IrDecoder::command(e));
        TEST_ASSERT_EQUAL(c.timing, (e.flags & SyncError) != 0);
    }
    Line gap; // 3 ms after the burst that ends bit 20: the frame ends there.
    gap.space(20000);
    gap.leader();
    gap.bytes({0x00, 0xFF});
    for (unsigned i = 0; i < 4; ++i) gap.bit(1);
    gap.burst();
    gap.space(3000);
    gap.frame({0x01, 0xFE, 0x02, 0xFD});
    gap.space(20000);
    decode(gap);
    TEST_ASSERT_EQUAL_UINT(2, result.count()); // The short frame (its last burst ends bit 20) and the next frame.
    TEST_ASSERT_BITS_HIGH(Framing, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT(20, IrDecoder::bits(result.event(0)));
    assertBytes(result.event(0), {0x00, 0xFF});
    TEST_ASSERT_EQUAL_HEX8(IrNecFrame, result.event(1).kind);
    TEST_ASSERT_EQUAL_HEX8(0x02, IrDecoder::command(result.event(1)));
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

void test_burst_and_leader_windows() {
    const struct { uint32_t burst; bool timing; } bursts[] = {{280, false}, {1120, false}, {250, true}, {1200, true}};
    for (const auto &c : bursts) {
        Line line;
        line.space(20000);
        line.leader();
        for (unsigned i = 0; i < 32; ++i) { // The burst under test in every 1 (a 0 is too short for 1200 us).
            const int one = (0xBA45FF00u >> i) & 1;
            line.bit(one, one || c.burst < 1125 ? c.burst : 560);
        }
        line.burst();
        line.space(20000);
        const auto &e = only(line);
        TEST_ASSERT_EQUAL_HEX8(0x45, IrDecoder::command(e));
        TEST_ASSERT_EQUAL(c.timing, (e.flags & SyncError) != 0);
    }
    const struct { uint32_t burst, space; uint8_t kind; bool timing; } leaders[] = {
        {9000, 4500, IrNecFrame, false}, {7000, 4500, IrNecFrame, false}, {12000, 4500, IrNecFrame, true},
        {9000, 3500, IrNecFrame, false}, {9000, 6000, IrNecFrame, true}, {9000, 3200, IrNecRepeat, true}};
    for (const auto &c : leaders) {
        Line line;
        line.space(20000);
        line.leader(c.burst, c.space);
        if (c.kind == IrNecFrame) { line.bytes({0x00, 0xFF, 0x45, 0xBA}); line.burst(); } else line.burst();
        line.space(20000);
        const auto &e = only(line);
        TEST_ASSERT_EQUAL_HEX8(c.kind, e.kind);
        TEST_ASSERT_EQUAL(c.timing, (e.flags & SyncError) != 0);
    }
    Line shortLeader; // 6 ms is no leader: the bursts after it are no frame.
    shortLeader.space(20000);
    shortLeader.leader(6000, 4500);
    shortLeader.bytes({0x00, 0xFF, 0x45, 0xBA});
    shortLeader.burst();
    shortLeader.space(20000);
    decode(shortLeader);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(IrFragment, result.event(0).kind);
}

// A transmitter's LED drive (38 kHz carrier, no receiver module) makes no leader: one fragment, no
// flood of events.
void test_raw_carrier_is_one_fragment() {
    Line line;
    line.space(5000);
    for (unsigned i = 0; i < 760; ++i) { line.burst(13); line.space(13); } // 20 ms of carrier.
    line.space(20000);
    line.frame({0x00, 0xFF, 0x45, 0xBA});
    line.space(20000);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(IrFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT32(5000, result.event(0).first);
    TEST_ASSERT_EQUAL_HEX8(IrNecFrame, result.event(1).kind);
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

void test_record_edges() {
    Line cut; // The record ends after 12 bits.
    cut.space(20000);
    cut.leader();
    cut.bytes({0x00});
    for (unsigned i = 0; i < 4; ++i) cut.bit(1);
    cut.burst(300);
    const auto &e = only(cut);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, e.flags);
    TEST_ASSERT_EQUAL_UINT(12, IrDecoder::bits(e));
    assertBytes(e, {0x00});

    Line begins; // Low from the first point, then a whole frame.
    begins.burst(400);
    begins.space(20000);
    begins.frame({0x00, 0xFF, 0x45, 0xBA});
    begins.space(20000);
    decode(begins);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(IrFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT32(0, result.event(0).first);

    Line leader; // The record ends in a leader's space.
    leader.space(20000);
    leader.frame({0x00, 0xFF, 0x45, 0xBA});
    leader.space(40000);
    leader.leader(9000, 1000);
    decode(leader);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(IrNecFrame, result.event(1).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(1).flags);
    TEST_ASSERT_EQUAL_UINT8(0, result.event(1).count);

    Line between; // Stray bursts between two frames: a Framing fragment.
    between.space(20000);
    between.frame({0x00, 0xFF, 0x45, 0xBA});
    between.space(30000);
    between.burst(500); between.space(3000); between.burst(500);
    between.space(30000);
    between.frame({0x00, 0xFF, 0x46, 0xB9});
    between.space(20000);
    decode(between);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_EQUAL_HEX8(IrFragment, result.event(1).kind);
    TEST_ASSERT_BITS_HIGH(Framing, result.event(1).flags);
    TEST_ASSERT_BITS_LOW(DecodeEvent::Cut, result.event(1).flags);
    TEST_ASSERT_EQUAL_HEX8(0x46, IrDecoder::command(result.event(2)));
}

void test_sample_rate_limits() {
    Line slow; // 5 kS/s: 560 us are 2.8 points.
    slow.unit = 200;
    slow.space(20000);
    slow.frame({0x00, 0xFF, 0x45, 0xBA});
    slow.space(20000);
    const auto &e = only(slow);
    TEST_ASSERT_BITS_HIGH(FsLow, e.flags);
    TEST_ASSERT_EQUAL_HEX8(0x45, IrDecoder::command(e)); // On clean edges it still reads.
    IrDecoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(Rational{10000, 1}));  // 5.6 points.
    TEST_ASSERT_TRUE(decoder.configure(Rational{25000, 7}));  // 2.0 points exactly.
    TEST_ASSERT_FALSE(decoder.configure(Rational{3000, 1}));  // 1.68 points: not rounded up to 2.
    TEST_ASSERT_FALSE(decoder.configure(Rational{0, 1}));
}

// What the table, Detail, the annotation strip and Save CSV make of a frame.
void test_table_and_csv_texts() {
    Settings settings;
    settings.protocol = Protocol::Ir;
    settings.channel = 1;
    TEST_ASSERT_EQUAL_UINT(2, settings.sources()); // The chosen channel is read: CH2.
    TEST_ASSERT_EQUAL_STRING("IR remote", Protocols::name(Protocol::Ir));
    Line line;
    line.space(20000);
    line.frame({0xA8, 0x57, 0x6D, 0x92});
    line.space(40000);
    line.repeat();
    line.space(20000);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    result.status = DecodeStatus::Done;
    result.samples = result.processed = line.points();
    result.channel = 1;
    TableText::Line text;
    TableText::row(result, 0, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, " A8   A8 57 6D 92")); // The address, then the bytes as sent.
    TEST_ASSERT_NOT_NULL(std::strstr(text, "ok"));
    TableText::row(result, 1, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, "repeat"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 0, text));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "IR NEC frame"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 5, text));
    TEST_ASSERT_EQUAL_STRING("NEC addr A8 cmd 6D  IR CH2", text);
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 6, text));
    TEST_ASSERT_EQUAL_STRING("addr 8 bit + inverse  cmd + inverse ok", text);
    char label[16];
    TableText::label(result, 0, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("A8:6D", label);
    TableText::label(result, 1, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("RPT", label);
    DecodeEvent bad = result.event(0);
    bad.flags = SyncError;
    TEST_ASSERT_EQUAL_STRING("TIM", TableText::code(bad));
    bad.flags = CheckFailed;
    TEST_ASSERT_EQUAL_STRING("CHK", TableText::code(bad));

    RecordKey key;
    key.valid = true;
    DecodeEvent first = result.event(0), second = result.event(1);
    uint8_t bytes[4];
    std::memcpy(bytes, result.pool(first.payload), 4);
    result.reset(key, 0, Protocol::Ir); // The same events under a valid record key.
    result.samplesPerSecond = Rational{1000000, 1};
    result.status = DecodeStatus::Done;
    result.samples = result.processed = line.points();
    first.payload = result.reserve(4);
    std::memcpy(result.pool(first.payload), bytes, 4);
    TEST_ASSERT_TRUE(result.append(first));
    TEST_ASSERT_TRUE(result.append(second));
    exporting::DecodeCsvStream stream;
    exporting::CsvContext context;
    context.lines[0].role = "IR";
    context.lineCount = 1;
    TEST_ASSERT_TRUE(stream.begin(result, context)); // Every descriptor readable: its kind named, its family the protocol's.
    std::string csv;
    uint8_t chunk[64];
    for (size_t n; (n = stream.read(chunk, sizeof chunk)) != 0;) csv.append(reinterpret_cast<const char *>(chunk), n);
    TEST_ASSERT_TRUE(stream.done());
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "# protocol=ir\r\n"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "ir_nec_frame"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "ir_nec_repeat"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), ",A8,8,"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "A8 57 6D 92"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_ti_example_frame);
    RUN_TEST(test_vishay_example_bits);
    RUN_TEST(test_frame_then_repeat_frames);
    RUN_TEST(test_inverse_checks);
    RUN_TEST(test_bit_distance);
    RUN_TEST(test_burst_and_leader_windows);
    RUN_TEST(test_raw_carrier_is_one_fragment);
    RUN_TEST(test_record_edges);
    RUN_TEST(test_sample_rate_limits);
    RUN_TEST(test_table_and_csv_texts);
    return UNITY_END();
}
