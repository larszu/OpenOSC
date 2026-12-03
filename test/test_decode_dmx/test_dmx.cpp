// DMX512 decoder (src/decode/protocols/dmx.cpp) on a synthetic line, MARK = 1: 5 MS/s, 20 points a bit
// (4 us). A packet here is a 100 us BREAK, a 12 us MAB and 8N2 slots, the START code first.
#include "openosc/decode/protocols/dmx.hpp"
#include <unity.h>
#include <initializer_list>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
constexpr uint32_t Bit = 20, Break = 25 * Bit, Mab = 3 * Bit; // Points.
constexpr uint32_t Spacing = 300 * Bit;                       // 1200 us: over the 1196 us BREAK to BREAK.
const Rational Fs{5000000, 1};
ResultSet result;

struct Line {
    std::vector<uint8_t> levels;
    void hold(int level, uint32_t points) { levels.insert(levels.end(), points, uint8_t(level)); }
    void slot(uint8_t value, int stop1 = 1, int stop2 = 1) {
        hold(0, Bit);
        for (unsigned i = 0; i < 8; ++i) hold((value >> i) & 1, Bit);
        hold(stop1, Bit);
        hold(stop2, Bit);
    }
    void header(uint8_t startCode, uint32_t mab = Mab) {
        hold(0, Break);
        hold(1, mab);
        slot(startCode);
    }
    void packet(uint8_t startCode, std::initializer_list<uint8_t> data) {
        header(startCode);
        for (const uint8_t value : data) slot(value);
    }
    uint32_t points() const { return uint32_t(levels.size()); }
    void padTo(uint32_t point) { if (points() < point) hold(1, point - points()); } // Idle up to a point.
    std::vector<Transition> transitions(bool inverted) const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, uint8_t(levels[i] ^ uint8_t(inverted)), 0});
        return out;
    }
};

void decode(const Line &line, bool inverted = false) {
    DmxDecoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(inverted, Fs));
    result.reset(RecordKey{}, 0, Protocol::Dmx512);
    decoder.start(result, line.levels.front() ^ int(inverted));
    const auto t = line.transitions(inverted);
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}

// Two packets a legal distance apart: the first is closed by the second one's BREAK.
Line twoPackets() {
    Line line;
    line.hold(1, 100);
    line.packet(0x00, {0x00, 0x7F, 0xFF});
    line.padTo(100 + Spacing);
    line.packet(0x17, {0xA5});
    line.hold(1, 100);
    return line;
}

void assertFirstPacket() {
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &e = result.event(0);
    const uint8_t data[] = {0x00, 0x7F, 0xFF};
    TEST_ASSERT_EQUAL_HEX8(DmxPacket, e.kind);
    TEST_ASSERT_EQUAL_UINT(0x00, DmxDecoder::startCode(e));
    TEST_ASSERT_EQUAL_UINT8(3, e.count);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(data, result.pool(e.payload), 3);
    TEST_ASSERT_EQUAL_UINT32(Break, DmxDecoder::breakPoints(e));
    TEST_ASSERT_EQUAL_UINT32(Mab, DmxDecoder::mabPoints(e));
    TEST_ASSERT_EQUAL_UINT32(100, e.first); // The BREAK's first point.
    TEST_ASSERT_BITS_LOW(uint16_t(ErrorFlags | FsLow | Note) | uint16_t(DecodeEvent::Cut) | uint16_t(DecodeEvent::Open), e.flags);
    TEST_ASSERT_EQUAL_UINT(0x17, DmxDecoder::startCode(result.event(1)));
    TEST_ASSERT_EQUAL_UINT8(1, result.event(1).count);
}
} // namespace

void setUp() {}
void tearDown() {}

void test_packet_with_its_break_mab_and_slots() {
    decode(twoPackets());
    assertFirstPacket();
    // Idle after the second packet's last slot at the record's end: more slots may follow.
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Open, result.event(1).flags);
    TEST_ASSERT_BITS_LOW(DecodeEvent::Cut, result.event(1).flags);
}

void test_inverted_line() {
    decode(twoPackets(), true);
    assertFirstPacket();
}

void test_record_end_inside_a_slot_is_cut() {
    Line line;
    line.hold(1, 100);
    line.packet(0x00, {0x11, 0x22});
    line.hold(0, 4 * Bit); // The START and three data bits of a third slot.
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(DmxPacket, result.event(0).kind);
    TEST_ASSERT_EQUAL_UINT8(2, result.event(0).count);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
}

void test_short_mab_is_a_timing_error() {
    Line line;
    line.hold(1, 100);
    line.header(0x00, Bit); // 4 us, under the 8 us minimum.
    line.slot(0x42);
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_BITS_HIGH(SyncError, e.flags);
    TEST_ASSERT_EQUAL_UINT32(Bit, DmxDecoder::mabPoints(e));
    TEST_ASSERT_EQUAL_UINT8(1, e.count); // The slots are still decoded.
    TEST_ASSERT_EQUAL_HEX8(0x42, *result.pool(e.payload));
}

void test_breaks_too_close_flag_the_packet_before() {
    Line line;
    line.hold(1, 100);
    line.packet(0x00, {0x01});
    line.hold(1, 100); // The second BREAK 220 us after the first.
    line.packet(0x00, {0x02});
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_HIGH(SyncError, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(SyncError, result.event(1).flags);
}

void test_stop_bit_at_space_ends_the_packet() {
    for (const bool second : {false, true}) { // Either of the two stop bits.
        Line line;
        line.hold(1, 100);
        line.packet(0x00, {0x11, 0x22});
        line.slot(0x33, second ? 1 : 0, second ? 0 : 1);
        line.slot(0x44);
        line.padTo(100 + Spacing);
        line.packet(0x00, {0x55});
        line.hold(1, 100);
        decode(line);
        TEST_ASSERT_EQUAL_UINT(2, result.count());
        const auto &e = result.event(0);
        TEST_ASSERT_BITS_HIGH(Framing, e.flags);
        TEST_ASSERT_EQUAL_UINT8(2, e.count); // The bad slot and every later one are discarded.
        TEST_ASSERT_EQUAL_HEX8(0x22, result.pool(e.payload)[1]);
        TEST_ASSERT_BITS_LOW(Framing, result.event(1).flags); // Decoding goes on at the next BREAK.
        TEST_ASSERT_EQUAL_HEX8(0x55, *result.pool(result.event(1).payload));
    }
}

void test_slots_past_512_are_a_length_error() {
    Line line;
    line.hold(1, 100);
    line.header(0x00);
    for (unsigned i = 1; i <= 513; ++i) line.slot(uint8_t(i));
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(3, result.count()); // Segments of 255, 255 and 2 data slots.
    TEST_ASSERT_EQUAL_UINT(512, DmxDecoder::slots(result, 0));
    TEST_ASSERT_EQUAL_UINT(1, DmxDecoder::firstSlot(result, 0));
    TEST_ASSERT_EQUAL_UINT(256, DmxDecoder::firstSlot(result, 1));
    TEST_ASSERT_EQUAL_UINT(511, DmxDecoder::firstSlot(result, 2));
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Continued, result.event(2).flags);
    TEST_ASSERT_EQUAL_HEX8(uint8_t(512), result.pool(result.event(2).payload)[1]); // Slot 512, not 513.
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(2).flags);
}

void test_break_without_a_start_code() {
    Line line;
    line.hold(1, 100);
    line.hold(0, Break);
    line.padTo(100 + Spacing); // Idle: no START code.
    line.packet(0x00, {0x01});
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(DmxBreak, e.kind);
    TEST_ASSERT_EQUAL_UINT32(100, e.first);
    TEST_ASSERT_EQUAL_UINT32(Break, DmxDecoder::breakPoints(e));
    TEST_ASSERT_EQUAL_HEX8(DmxPacket, result.event(1).kind);
}

void test_activity_before_the_first_break_is_a_fragment() {
    Line line;
    line.hold(1, 100);
    line.slot(0x5A); // The end of a packet whose BREAK is not in the record.
    line.hold(1, 100);
    line.packet(0x00, {0x01});
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(DmxFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT32(100, result.event(0).first);
    TEST_ASSERT_EQUAL_HEX8(DmxPacket, result.event(1).kind);
}

void test_break_from_the_first_point_is_noted() {
    Line line;
    line.hold(0, Break); // At space when the record begins: the BREAK may be longer.
    line.hold(1, Mab);
    line.slot(0x00);
    line.slot(0x99);
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(DmxPacket, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(Note, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(0x99, *result.pool(result.event(0).payload));
}

void test_too_low_sample_rate_is_refused() {
    DmxDecoder decoder;
    TEST_ASSERT_FALSE(decoder.configure(false, Rational{250000, 1})); // One point a bit.
    TEST_ASSERT_FALSE(decoder.configure(false, Rational{0, 1}));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_packet_with_its_break_mab_and_slots);
    RUN_TEST(test_inverted_line);
    RUN_TEST(test_record_end_inside_a_slot_is_cut);
    RUN_TEST(test_short_mab_is_a_timing_error);
    RUN_TEST(test_breaks_too_close_flag_the_packet_before);
    RUN_TEST(test_stop_bit_at_space_ends_the_packet);
    RUN_TEST(test_slots_past_512_are_a_length_error);
    RUN_TEST(test_break_without_a_start_code);
    RUN_TEST(test_activity_before_the_first_break_is_a_fragment);
    RUN_TEST(test_break_from_the_first_point_is_noted);
    RUN_TEST(test_too_low_sample_rate_is_refused);
    return UNITY_END();
}
