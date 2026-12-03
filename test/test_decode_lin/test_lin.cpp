// LIN decoder (src/decode/protocols/lin.cpp) on a synthetic RXD line: 384 kS/s, 19200 Bd nominal,
// 20 points a bit. A frame is a 13-bit break, a 1-bit delimiter, SYNC 0x55, the PID, data and checksum.
#include "openosc/decode/protocols/lin.hpp"
#include <unity.h>
#include <initializer_list>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
constexpr uint32_t Nominal = 20; // Points a bit at the nominal baud rate.
const Rational Fs{384000, 1};
ResultSet result;

// DecodeEvent::aux of a LinFrame, as lin.hpp describes it.
constexpr uint32_t EnhancedModel = 1u << 16, LengthFromTable = 1u << 17;
// Nothing wrong with the frame and all of it in the record.
constexpr uint16_t Problems = uint16_t(ErrorFlags | NotChecked | LengthUnknown) | uint16_t(DecodeEvent::Cut) |
                              uint16_t(DecodeEvent::Open);

// ID 0x10 with its parity: P0 = ID0^ID1^ID2^ID4 = 1, P1 = !(ID1^ID3^ID4^ID5) = 0.
constexpr uint8_t Pid10 = 0x50;
// The data of every frame here. Classic checksum (carry added back at each step):
// 0x4A+0x55 = 0x9F, +0x93 = 0x132 -> 0x33, +0xE5 = 0x118 -> 0x19, inverted 0xE6.
// Enhanced, from the PID: 0x50+0x4A = 0x9A, +0x55 = 0xEF, +0x93 = 0x182 -> 0x83, +0xE5 = 0x168 -> 0x69,
// inverted 0x96.
const uint8_t Data[] = {0x4A, 0x55, 0x93, 0xE5};
constexpr uint8_t ClassicSum = 0xE6, EnhancedSum = 0x96;

// A line idling at mark (recessive). `bit` is the points a bit of what is appended next.
struct Line {
    std::vector<uint8_t> levels;
    uint32_t bit = Nominal;
    void hold(int level, uint32_t bits) { levels.insert(levels.end(), bits * bit, uint8_t(level)); }
    void character(uint8_t value) { // 8N1, LSB first.
        hold(0, 1);
        for (unsigned i = 0; i < 8; ++i) hold((value >> i) & 1, 1);
        hold(1, 1);
    }
    void bytes(std::initializer_list<uint8_t> values) { for (const uint8_t value : values) character(value); }
    void header(uint8_t pid) {
        hold(0, 13);
        hold(1, 1);
        bytes({0x55, pid});
    }
    // ID 0x10 with the four data bytes and this checksum.
    void frame(uint8_t checksum) {
        header(Pid10);
        bytes({Data[0], Data[1], Data[2], Data[3], checksum});
    }
    uint32_t points() const { return uint32_t(levels.size()); }
    std::vector<Transition> transitions() const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, levels[i], 0});
        return out;
    }
};

// ID 0x10 carries four data bytes; the diagnostic IDs keep their eight.
LinOptions options() {
    LinOptions o;
    o.lengths[0x10] = 4;
    return o;
}

void decode(const Line &line, const LinOptions &o, const Rational &fs = Fs) {
    LinDecoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(o, fs));
    result.reset(RecordKey{}, 0, Protocol::Lin);
    decoder.start(result, line.levels.front());
    const auto t = line.transitions();
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}
} // namespace

void setUp() {}
void tearDown() {}

void test_protected_id_adds_the_parity_bits() {
    TEST_ASSERT_EQUAL_HEX8(0x3C, LinDecoder::protectedId(0x3C)); // Master request.
    TEST_ASSERT_EQUAL_HEX8(0x7D, LinDecoder::protectedId(0x3D)); // Slave response.
    TEST_ASSERT_EQUAL_HEX8(0x80, LinDecoder::protectedId(0x00)); // No bit set: P0 = 0, P1 = 1.
    TEST_ASSERT_EQUAL_HEX8(0xC1, LinDecoder::protectedId(0x01)); // ID0 is in P0 only.
    TEST_ASSERT_EQUAL_HEX8(0x42, LinDecoder::protectedId(0x02)); // ID1 is in both.
    TEST_ASSERT_EQUAL_HEX8(0xBF, LinDecoder::protectedId(0x3F));
    TEST_ASSERT_EQUAL_HEX8(Pid10, LinDecoder::protectedId(0x10));
}

void test_checksum_adds_the_carry_and_inverts() {
    TEST_ASSERT_EQUAL_HEX8(ClassicSum, LinDecoder::checksum(Data, 4, 0));
    TEST_ASSERT_EQUAL_HEX8(EnhancedSum, LinDecoder::checksum(Data, 4, Pid10));
    const uint8_t full[] = {0x80, 0x7F}; // A sum of exactly 0xFF has no carry to add.
    TEST_ASSERT_EQUAL_HEX8(0x00, LinDecoder::checksum(full, 2, 0));
}

void test_frame_with_enhanced_checksum() {
    Line line;
    line.hold(1, 30);
    line.frame(EnhancedSum);
    const uint32_t end = line.points();
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX32(Pid10, e.field);
    TEST_ASSERT_EQUAL_UINT8(4, e.count);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(Data, result.pool(e.payload), 4);
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
    TEST_ASSERT_EQUAL_HEX8(EnhancedSum, e.aux & 0xFF);        // Received.
    TEST_ASSERT_EQUAL_HEX8(EnhancedSum, (e.aux >> 8) & 0xFF); // Computed.
    TEST_ASSERT_BITS_HIGH(EnhancedModel | LengthFromTable, e.aux);
    TEST_ASSERT_EQUAL_UINT32(30 * Nominal, e.first); // The break's first point.
    TEST_ASSERT_TRUE(e.last > end - Nominal && e.last <= end); // In or at the end of the checksum's stop bit.
}

void test_wrong_checksum_is_check_failed() {
    Line line;
    line.hold(1, 30);
    line.frame(EnhancedSum ^ 0x01);
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_BITS_HIGH(CheckFailed, e.flags);
    TEST_ASSERT_BITS_LOW(NotChecked, e.flags); // It was compared.
    TEST_ASSERT_EQUAL_HEX8(EnhancedSum ^ 0x01, e.aux & 0xFF);
    TEST_ASSERT_EQUAL_HEX8(EnhancedSum, (e.aux >> 8) & 0xFF);
}

void test_classic_checksum_model() {
    Line line;
    line.hold(1, 30);
    line.frame(ClassicSum);
    line.hold(1, 30);
    LinOptions o = options();
    o.checksum = LinOptions::Checksum::Classic;
    decode(line, o);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(EnhancedModel, result.event(0).aux);
    decode(line, options()); // The same frame under the enhanced model: the PID is missing from its sum.
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(0).flags);
}

void test_diagnostic_frame_uses_the_classic_checksum() {
    Line line;
    line.hold(1, 30);
    line.header(0x3C);
    line.bytes({1, 2, 3, 4, 5, 6, 7, 8, 0xDB}); // 1+2+..+8 = 0x24, inverted 0xDB.
    line.hold(1, 30);
    decode(line, options()); // Enhanced for every other ID.
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX32(0x3C, e.field);
    TEST_ASSERT_EQUAL_UINT8(8, e.count);
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
    TEST_ASSERT_BITS_LOW(EnhancedModel, e.aux);
}

void test_pid_parity_error_leaves_the_length_unknown() {
    Line line;
    line.hold(1, 30);
    line.header(0x10); // ID 0x10 without its P0.
    line.bytes({Data[0], Data[1], Data[2], Data[3], EnhancedSum});
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX32(0x10, e.field); // The PID as received.
    TEST_ASSERT_BITS_HIGH(ParityError | LengthUnknown | NotChecked, e.flags);
    TEST_ASSERT_BITS_LOW(CheckFailed, e.flags);
}

void test_unknown_length_keeps_raw_bytes_to_the_next_break() {
    Line line;
    line.hold(1, 30);
    line.header(0x11); // ID 0x11, not in the table: P0 = 1^0^0^1 = 0, P1 = !(0^0^1^0) = 0.
    line.bytes({Data[0], Data[1], Data[2], Data[3], EnhancedSum});
    line.hold(1, 5);
    line.frame(EnhancedSum);
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &raw = result.event(0);
    TEST_ASSERT_EQUAL_HEX32(0x11, raw.field);
    TEST_ASSERT_BITS_HIGH(LengthUnknown | NotChecked, raw.flags);
    TEST_ASSERT_BITS_LOW(ErrorFlags, raw.flags);
    TEST_ASSERT_BITS_LOW(LengthFromTable, raw.aux);
    TEST_ASSERT_EQUAL_UINT8(5, raw.count); // Every byte after the PID, the checksum too.
    TEST_ASSERT_EQUAL_HEX8_ARRAY(Data, result.pool(raw.payload), 4);
    TEST_ASSERT_EQUAL_HEX8(EnhancedSum, result.pool(raw.payload)[4]);
    TEST_ASSERT_EQUAL_HEX32(Pid10, result.event(1).field);
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

void test_header_without_response_is_no_ack() {
    Line line;
    line.hold(1, 30);
    line.header(Pid10);
    line.hold(1, 20);
    line.frame(EnhancedSum); // Its break ends the header before it.
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX32(Pid10, e.field);
    TEST_ASSERT_EQUAL_UINT8(0, e.count);
    TEST_ASSERT_BITS_HIGH(NoAck | NotChecked, e.flags);
    TEST_ASSERT_BITS_LOW(Framing | CheckFailed, e.flags);
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

void test_short_response_is_a_framing_error() {
    Line line;
    line.hold(1, 30);
    line.header(Pid10);
    line.bytes({Data[0], Data[1]}); // Two of the four data bytes.
    line.hold(1, 20);
    line.frame(EnhancedSum);
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_UINT8(2, e.count);
    TEST_ASSERT_BITS_HIGH(Framing | NotChecked, e.flags);
    TEST_ASSERT_BITS_LOW(NoAck | CheckFailed, e.flags);
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

// 22 points a bit, 10 % slow. The nominal 20 would sample data bit 7 at point 170 of a character, in
// its bit 6 (154..176): only the bit time measured on SYNC reads these bytes right.
void test_sync_sets_the_bit_time_of_the_frame() {
    Line line;
    line.bit = 22;
    line.hold(1, 30);
    line.frame(EnhancedSum);
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX32(Pid10, e.field);
    TEST_ASSERT_EQUAL_UINT8(4, e.count);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(Data, result.pool(e.payload), 4);
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
}

void test_sync_outside_the_tolerance_is_a_sync_error() {
    Line slow; // 26 points a bit, 30 % slow: past the default 15 %.
    slow.bit = 26;
    slow.hold(1, 30);
    slow.frame(EnhancedSum);
    slow.hold(1, 30);
    decode(slow, options());
    TEST_ASSERT_TRUE(result.count() >= 1); // What follows the refused SYNC is no part of the frame.
    TEST_ASSERT_EQUAL_HEX8(LinFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(SyncError | NotChecked, result.event(0).flags);

    // The nominal bit time over the eight bits of SYNC (160 points), but the edge due at point 40 comes
    // at 47: more than a quarter bit (5 points) from its bit boundary.
    Line shifted;
    shifted.hold(1, 30);
    shifted.hold(0, 13);
    shifted.hold(1, 1);
    shifted.bit = 1; // Counts in points from here.
    shifted.hold(0, 20); // START.
    shifted.hold(1, 27);
    shifted.hold(0, 13);
    for (unsigned i = 0; i < 3; ++i) { shifted.hold(1, 20); shifted.hold(0, 20); }
    shifted.hold(1, 20); // Stop.
    shifted.bit = Nominal;
    shifted.bytes({Pid10, Data[0], Data[1], Data[2], Data[3], EnhancedSum});
    shifted.hold(1, 30);
    decode(shifted, options());
    TEST_ASSERT_TRUE(result.count() >= 1);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(SyncError | NotChecked, result.event(0).flags);
}

void test_break_needs_eleven_dominant_bits() {
    Line ten; // A 0x00 with a framing error: no break.
    ten.hold(1, 30);
    ten.hold(0, 10);
    ten.hold(1, 30);
    decode(ten, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(LinFragment, result.event(0).kind); // Activity before the first break.
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);

    Line eleven;
    eleven.hold(1, 30);
    eleven.hold(0, 11);
    eleven.hold(1, 30);
    decode(eleven, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(LinFrame, result.event(0).kind);
    TEST_ASSERT_EQUAL_UINT32(30 * Nominal, result.event(0).first);
    TEST_ASSERT_BITS_HIGH(NotChecked, result.event(0).flags); // A header the record never completes.
}

void test_bytes_between_frames_are_a_framing_fragment() {
    Line line;
    line.hold(1, 30);
    line.frame(EnhancedSum);
    line.hold(1, 5);
    const uint32_t stray = line.points();
    line.character(0xA5); // No break before it.
    line.hold(1, 5);
    const uint32_t second = line.points();
    line.frame(EnhancedSum);
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    const auto &e = result.event(1);
    TEST_ASSERT_EQUAL_HEX8(LinFragment, e.kind);
    TEST_ASSERT_BITS_HIGH(Framing, e.flags);
    TEST_ASSERT_BITS_LOW(DecodeEvent::Cut, e.flags); // All of it is in the record.
    TEST_ASSERT_EQUAL_UINT32(stray, e.first);
    TEST_ASSERT_TRUE(e.last <= second); // It ends by the next break.
    TEST_ASSERT_EQUAL_HEX8(LinFrame, result.event(2).kind);
    TEST_ASSERT_EQUAL_UINT32(second, result.event(2).first);
    TEST_ASSERT_BITS_LOW(Problems, result.event(2).flags);
}

void test_short_delimiter_is_a_framing_error() {
    Line line;
    line.hold(1, 30);
    line.hold(0, 13);
    line.bit = 1;
    line.hold(1, 5); // A quarter bit of delimiter, where at least one bit is due.
    line.bit = Nominal;
    line.bytes({0x55, Pid10, Data[0], Data[1], Data[2], Data[3], EnhancedSum});
    line.hold(1, 30);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, e.kind);
    TEST_ASSERT_BITS_HIGH(Framing, e.flags);
    TEST_ASSERT_EQUAL_HEX32(Pid10, e.field); // The frame behind it is still read.
    TEST_ASSERT_EQUAL_UINT8(4, e.count);
    TEST_ASSERT_BITS_LOW(CheckFailed | SyncError, e.flags);
}

void test_frame_past_the_record_is_cut() {
    Line line;
    line.hold(1, 30);
    line.header(Pid10);
    line.bytes({Data[0], Data[1]});
    line.hold(0, 1); // The START and three bits of a third byte, then the record ends.
    line.hold(1, 3);
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX32(Pid10, e.field);
    TEST_ASSERT_EQUAL_UINT8(2, e.count); // The two whole data bytes.
    TEST_ASSERT_BITS_HIGH(uint16_t(DecodeEvent::Cut) | uint16_t(NotChecked), e.flags);
    TEST_ASSERT_BITS_LOW(CheckFailed, e.flags);
    TEST_ASSERT_TRUE(e.last <= line.points());
}

void test_break_at_the_record_end_is_a_cut_frame() {
    Line line;
    line.hold(1, 30);
    line.frame(EnhancedSum);
    line.hold(1, 5);
    const uint32_t second = line.points();
    line.hold(0, 15); // Dominant to the record's last point.
    decode(line, options());
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    const auto &e = result.event(1);
    TEST_ASSERT_EQUAL_HEX8(LinFrame, e.kind);
    TEST_ASSERT_EQUAL_UINT32(second, e.first);
    TEST_ASSERT_BITS_HIGH(uint16_t(DecodeEvent::Cut) | uint16_t(NotChecked), e.flags);
    TEST_ASSERT_EQUAL_UINT8(0, e.count);
    TEST_ASSERT_TRUE(e.last <= line.points());
}

void test_fewer_than_five_points_a_bit_is_fs_low() {
    Line low; // 76.8 kS/s: four points a bit.
    low.bit = 4;
    low.hold(1, 30);
    low.frame(EnhancedSum);
    low.hold(1, 30);
    decode(low, options(), Rational{76800, 1});
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(LinFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(FsLow, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX32(Pid10, result.event(0).field); // On clean edges it still reads.

    Line enough; // 96 kS/s: five points a bit.
    enough.bit = 5;
    enough.hold(1, 30);
    enough.frame(EnhancedSum);
    enough.hold(1, 30);
    decode(enough, options(), Rational{96000, 1});
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_LOW(FsLow | Problems, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT8(4, result.event(0).count);
}

void test_invalid_configuration_is_refused() {
    LinDecoder decoder;
    LinOptions o = options();
    o.baud = 0;
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.baud = 384000; // One point a bit: below the two points a bit the clock needs.
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.breakBits = 9;
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o.breakBits = 41;
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.lengths[0x10] = 9; // A LIN frame carries at most eight data bytes.
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.syncTolerancePermille = 501;
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_protected_id_adds_the_parity_bits);
    RUN_TEST(test_checksum_adds_the_carry_and_inverts);
    RUN_TEST(test_frame_with_enhanced_checksum);
    RUN_TEST(test_wrong_checksum_is_check_failed);
    RUN_TEST(test_classic_checksum_model);
    RUN_TEST(test_diagnostic_frame_uses_the_classic_checksum);
    RUN_TEST(test_pid_parity_error_leaves_the_length_unknown);
    RUN_TEST(test_unknown_length_keeps_raw_bytes_to_the_next_break);
    RUN_TEST(test_header_without_response_is_no_ack);
    RUN_TEST(test_short_response_is_a_framing_error);
    RUN_TEST(test_sync_sets_the_bit_time_of_the_frame);
    RUN_TEST(test_sync_outside_the_tolerance_is_a_sync_error);
    RUN_TEST(test_break_needs_eleven_dominant_bits);
    RUN_TEST(test_bytes_between_frames_are_a_framing_fragment);
    RUN_TEST(test_short_delimiter_is_a_framing_error);
    RUN_TEST(test_frame_past_the_record_is_cut);
    RUN_TEST(test_break_at_the_record_end_is_a_cut_frame);
    RUN_TEST(test_fewer_than_five_points_a_bit_is_fs_low);
    RUN_TEST(test_invalid_configuration_is_refused);
    return UNITY_END();
}
