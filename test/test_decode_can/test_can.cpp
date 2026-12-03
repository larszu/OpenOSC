// CAN decoder (src/decode/protocols/can_fd.cpp), Classical and ISO CAN FD, on a synthetic RXD line
// (dominant = low): 20 MS/s, 500 kbit/s nominal (40 points a bit), 2 Mbit/s data (10 points), both sample
// points at 80 %. The frames come from the encoder below, written from the frame layout and not from the
// decoder: bit stuffing, the CRCs, the FD stuff count and fixed stuff bits.
#include "openosc/decode/protocols/can.hpp"
#include "openosc/decode/protocols/can_fd_view.hpp"
#include <unity.h>
#include <initializer_list>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
constexpr uint32_t Nominal = 40, Data = 10; // Points a bit.
const Rational Fs{20000000, 1};
ResultSet result;
using Bits = std::vector<uint8_t>;

void put(Bits &bits, uint32_t value, unsigned count) {
    for (unsigned i = count; i-- > 0;) bits.push_back((value >> i) & 1u);
}
// A CRC over bits, MSB first, the polynomial without its top term.
uint32_t crc(const Bits &bits, unsigned width, uint32_t polynomial, uint32_t init) {
    const uint32_t top = 1u << (width - 1), mask = (top << 1) - 1u;
    uint32_t value = init;
    for (const uint8_t bit : bits) {
        const bool feedback = ((value & top) != 0) != (bit != 0);
        value = (value << 1) & mask;
        if (feedback) value ^= polynomial;
    }
    return value;
}
// After five equal bits one of the other value. `trailing`: also after a run that ends the input.
Bits stuff(const Bits &in, bool trailing, unsigned *added = nullptr) {
    Bits out;
    int last = -1;
    unsigned run = 0, count = 0;
    for (size_t i = 0; i < in.size(); ++i) {
        const int bit = in[i];
        out.push_back(uint8_t(bit));
        if (bit == last) ++run; else { last = bit; run = 1; }
        if (run == 5 && (trailing || i + 1 < in.size())) { out.push_back(uint8_t(bit ^ 1)); last = bit ^ 1; run = 1; ++count; }
    }
    if (added) *added = count;
    return out;
}

struct Frame {
    uint32_t id = 0x123;
    bool extended = false, rtr = false;
    unsigned dlc = 0;
    std::vector<uint8_t> data;
    // What a test changes to make a bad frame.
    uint32_t crcXor = 0;
    int ack = 0, crcDelimiter = 1;
    unsigned stuffCountAdd = 0; // FD: added to the stuff count that is sent.
    bool brs = false, esi = false, badFixedStuff = false; // FD; the last: the first fixed stuff bit repeats its bit.
};
struct Line {
    std::vector<uint8_t> levels;
    uint32_t crcSent = 0;
    void hold(int level, uint32_t points) { levels.insert(levels.end(), points, uint8_t(level)); }
    void bits(const Bits &values, uint32_t points = Nominal) { for (const uint8_t bit : values) hold(bit, points); }
    void idle(unsigned nominalBits = 12) { hold(1, nominalBits * Nominal); }
    void tail(const Frame &f) { // ACK slot, ACK delimiter and the seven EOF bits.
        hold(f.ack, Nominal);
        hold(1, 8 * Nominal);
    }
    // Classical: SOF, ID, RTR, IDE, r0, DLC, data and CRC-15, stuffed to the end of the CRC.
    void classical(const Frame &f) {
        Bits b;
        put(b, 0, 1);
        if (f.extended) { put(b, f.id >> 18, 11); put(b, 3, 2); put(b, f.id & 0x3FFFFu, 18); put(b, f.rtr, 1); put(b, 0, 2); }
        else { put(b, f.id, 11); put(b, f.rtr, 1); put(b, 0, 2); }
        put(b, f.dlc, 4);
        for (const uint8_t byte : f.data) put(b, byte, 8);
        crcSent = crc(b, 15, 0x4599, 0) ^ f.crcXor;
        put(b, crcSent, 15);
        bits(stuff(b, true));
        hold(f.crcDelimiter, Nominal);
        tail(f);
    }
    // ISO CAN FD, base format: SOF, ID, RRS, IDE, FDF, res, BRS, ESI, DLC and data with dynamic stuffing;
    // then a fixed stuff bit, the stuff count (Gray, even parity) and the CRC with a fixed stuff bit after
    // every fourth bit. With BRS the data rate runs from the BRS bit's sample point to the CRC delimiter's.
    void fd(const Frame &f) {
        Bits b;
        put(b, 0, 1); put(b, f.id, 11); put(b, 0, 2); put(b, 1, 1); put(b, 0, 1); put(b, f.brs, 1);
        const size_t brsBit = stuff(b, false).size() - 1;
        put(b, f.esi, 1); put(b, f.dlc, 4);
        for (const uint8_t byte : f.data) put(b, byte, 8);
        unsigned stuffBits = 0;
        Bits sent = stuff(b, false, &stuffBits);
        const unsigned count = (stuffBits + f.stuffCountAdd) & 7u, gray = count ^ (count >> 1);
        Bits check;
        put(check, gray, 3);
        put(check, ((gray >> 2) ^ (gray >> 1) ^ gray) & 1u, 1);
        Bits covered = sent;
        covered.insert(covered.end(), check.begin(), check.end());
        const bool wide = f.dlc > 10;
        crcSent = (wide ? crc(covered, 21, 0x102899, 1u << 20) : crc(covered, 17, 0x1685B, 1u << 16)) ^ f.crcXor;
        put(check, crcSent, wide ? 21 : 17);
        for (size_t i = 0; i < check.size(); ++i) {
            if (i % 4 == 0) sent.push_back(uint8_t(sent.back() ^ (f.badFixedStuff && !i ? 0u : 1u))); // Fixed stuff bit.
            sent.push_back(check[i]);
        }
        for (size_t i = 0; i < sent.size(); ++i)
            hold(sent[i], !f.brs || i < brsBit ? Nominal : i == brsBit ? Nominal * 8 / 10 + Data * 2 / 10 : Data);
        hold(f.crcDelimiter, f.brs ? Data * 8 / 10 + Nominal * 2 / 10 : Nominal);
        tail(f);
    }
    uint32_t points() const { return uint32_t(levels.size()); }
    std::vector<Transition> transitions(bool inverted) const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, uint8_t(levels[i] ^ uint8_t(inverted)), 0});
        return out;
    }
};

CanOptions options() {
    CanOptions o;
    o.samplePointPermille = o.dataSamplePointPermille = 800;
    return o; // 500 kbit/s, 2 Mbit/s.
}
void decode(const Line &line, const CanOptions &o = options(), const Rational &fs = Fs) {
    CanDecoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(o, fs));
    result.reset(RecordKey{}, 0, Protocol::Can);
    decoder.start(result, line.levels.front() ^ int(o.dominantHigh));
    const auto t = line.transitions(o.dominantHigh);
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}
// One frame between two idle stretches.
template <class Send> Line one(Send send) {
    Line line;
    line.idle();
    send(line);
    line.idle();
    return line;
}
constexpr uint16_t Problems = uint16_t(ErrorFlags | NotChecked | FsLow | Note) | uint16_t(DecodeEvent::Cut);
} // namespace

void setUp() {}
void tearDown() {}

// The check values of the CRC catalogue (CRC-15/CAN, CRC-17/CAN-FD, CRC-21/CAN-FD): the CRC of the
// ASCII digits "123456789", MSB first, from an all-zero register.
void test_crc_steps_match_the_published_check_values() {
    Bits digits;
    for (const char c : {'1', '2', '3', '4', '5', '6', '7', '8', '9'}) put(digits, uint8_t(c), 8);
    uint16_t c15 = 0;
    uint32_t c17 = 0, c21 = 0;
    for (const uint8_t bit : digits) {
        c15 = CanDecoder::crc15(c15, bit);
        c17 = CanDecoder::crc17(c17, bit);
        c21 = CanDecoder::crc21(c21, bit);
    }
    TEST_ASSERT_EQUAL_HEX16(0x059E, c15);
    TEST_ASSERT_EQUAL_HEX32(0x04F03, c17);
    TEST_ASSERT_EQUAL_HEX32(0x0ED841, c21);
    TEST_ASSERT_EQUAL_HEX32(0x059E, crc(digits, 15, 0x4599, 0)); // The encoder's own.
    TEST_ASSERT_EQUAL_HEX32(0x04F03, crc(digits, 17, 0x1685B, 0));
    TEST_ASSERT_EQUAL_HEX32(0x0ED841, crc(digits, 21, 0x102899, 0));
}

void test_classical_base_frame() {
    Frame f;
    f.dlc = 2; f.data = {0xDE, 0xAD};
    const Line line = one([&](Line &l) { l.classical(f); });
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    const auto &e = result.event(0);
    TEST_ASSERT_EQUAL_HEX8(CanFrame, e.kind);
    TEST_ASSERT_EQUAL_HEX32(0x123, e.field);
    TEST_ASSERT_EQUAL_UINT(2, formatMeta(e.format)); // The DLC.
    TEST_ASSERT_EQUAL_UINT8(2, e.count);
    TEST_ASSERT_EQUAL_HEX8(0xDE, result.pool(e.payload)[0]);
    TEST_ASSERT_EQUAL_HEX8(0xAD, result.pool(e.payload)[1]);
    TEST_ASSERT_EQUAL_HEX32(line.crcSent, e.aux & 0x7FFF);         // Received.
    TEST_ASSERT_EQUAL_HEX32(line.crcSent, (e.aux >> 15) & 0x7FFF); // Computed.
    TEST_ASSERT_BITS_LOW(Problems, e.flags);
    TEST_ASSERT_EQUAL_UINT32(12 * Nominal, e.first); // SOF.
}

void test_extended_and_remote_frames() {
    Frame extended;
    extended.id = 0x18DAF110; extended.extended = true; extended.dlc = 1; extended.data = {0x3E};
    decode(one([&](Line &l) { l.classical(extended); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX32(0x18DAF110u | (1u << 29), result.event(0).field); // IDE in bit 29.
    TEST_ASSERT_EQUAL_HEX8(0x3E, *result.pool(result.event(0).payload));
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);

    Frame remote;
    remote.rtr = true; remote.dlc = 4; // No data field.
    decode(one([&](Line &l) { l.classical(remote); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX32(0x123u | (1u << 30), result.event(0).field); // RTR in bit 30.
    TEST_ASSERT_EQUAL_UINT(4, formatMeta(result.event(0).format));
    TEST_ASSERT_EQUAL_UINT8(0, result.event(0).count);
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
}

void test_dlc_above_eight_carries_eight_bytes() {
    Frame f;
    f.dlc = 12; f.data = {1, 2, 3, 4, 5, 6, 7, 8};
    decode(one([&](Line &l) { l.classical(f); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_UINT8(8, result.event(0).count);
    TEST_ASSERT_EQUAL_UINT(12, formatMeta(result.event(0).format));
    TEST_ASSERT_BITS_HIGH(Note, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(ErrorFlags, result.event(0).flags);
}

void test_two_frames_three_intermission_bits_apart() {
    Frame a, b;
    a.dlc = 1; a.data = {0x11};
    b.id = 0x7FF; b.dlc = 1; b.data = {0x22};
    Line line;
    line.idle();
    line.classical(a);
    line.hold(1, 3 * Nominal);
    line.classical(b);
    line.idle();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX32(0x123, result.event(0).field);
    TEST_ASSERT_EQUAL_HEX32(0x7FF, result.event(1).field);
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags | result.event(1).flags);
}

void test_wrong_crc_missing_ack_and_form_error() {
    Frame f;
    f.dlc = 1; f.data = {0x55};
    f.crcXor = 0x0010;
    decode(one([&](Line &l) { l.classical(f); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(NoAck | Framing | NotChecked, result.event(0).flags);

    f.crcXor = 0; f.ack = 1; // Nobody acknowledged.
    decode(one([&](Line &l) { l.classical(f); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(NoAck, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(CheckFailed | Framing, result.event(0).flags);

    f.ack = 0; f.crcDelimiter = 0; // A dominant CRC delimiter.
    decode(one([&](Line &l) { l.classical(f); }));
    TEST_ASSERT_TRUE(result.count() >= 1);
    TEST_ASSERT_EQUAL_HEX8(CanFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(Framing, result.event(0).flags);
}

void test_six_equal_bits_are_a_stuff_error_with_its_error_flag() {
    Line line;
    line.idle();
    Bits start;
    put(start, 0, 1); put(start, 0x555, 11); // SOF and an alternating ID: no stuff bit yet.
    line.bits(start);
    line.hold(0, 12 * Nominal); // Six dominant bits where five may be equal, and an error flag over them.
    line.idle();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(CanFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(StuffError | NotChecked, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(CanErrorFlag, result.event(1).kind);
    TEST_ASSERT_BITS_HIGH(Note, result.event(1).flags);
}

void test_dominant_first_intermission_bit_is_an_overload() {
    Frame f;
    f.dlc = 1; f.data = {0x55};
    Line line;
    line.idle();
    line.classical(f);
    line.hold(0, 6 * Nominal); // The overload flag.
    line.idle();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(CanFrame, result.event(0).kind);
    TEST_ASSERT_BITS_LOW(ErrorFlags, result.event(0).flags); // The frame before it stays valid.
    TEST_ASSERT_EQUAL_HEX8(CanOverload, result.event(1).kind);
    TEST_ASSERT_EQUAL_UINT32(6, result.event(1).aux); // Its bits.
}

void test_dominant_high_line() {
    Frame f;
    f.dlc = 2; f.data = {0xDE, 0xAD};
    CanOptions o = options();
    o.dominantHigh = true; // CANH - CANL: the same frame with the levels the other way round.
    decode(one([&](Line &l) { l.classical(f); }), o);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX32(0x123, result.event(0).field);
    TEST_ASSERT_EQUAL_UINT8(2, result.event(0).count);
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
}

void test_record_edges_cut_a_frame() {
    Frame f;
    f.dlc = 2; f.data = {0xDE, 0xAD};
    Line whole;
    whole.classical(f);
    Line head; // The record ends inside the data field.
    head.idle();
    head.levels.insert(head.levels.end(), whole.levels.begin(), whole.levels.begin() + 30 * Nominal);
    decode(head);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(CanFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(uint16_t(DecodeEvent::Cut) | uint16_t(NotChecked), result.event(0).flags);

    Line rest; // The record begins inside a frame: no 11 recessive bits before this activity.
    rest.levels.assign(whole.levels.begin() + 10 * Nominal, whole.levels.end());
    rest.idle();
    rest.classical(f);
    rest.idle();
    decode(rest);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(CanFragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_HEX8(CanFrame, result.event(1).kind);
    TEST_ASSERT_BITS_LOW(Problems, result.event(1).flags);
}

void test_fd_frame_at_the_nominal_rate() {
    Frame f;
    f.id = 0x2A5; f.dlc = 2; f.data = {0xDE, 0xAD};
    const Line line = one([&](Line &l) { l.fd(f); });
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    CanFdView v;
    TEST_ASSERT_TRUE(CanFdView::of(result, 0, v));
    TEST_ASSERT_TRUE(v.fd);
    TEST_ASSERT_FALSE(v.brs);
    TEST_ASSERT_EQUAL_HEX32(0x2A5, v.id);
    TEST_ASSERT_EQUAL_UINT8(2, v.dlc);
    TEST_ASSERT_EQUAL_UINT(2, v.count);
    TEST_ASSERT_EQUAL_HEX8(0xDE, v.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xAD, v.data[1]);
    TEST_ASSERT_EQUAL_UINT8(17, v.crcBits);
    TEST_ASSERT_EQUAL_HEX32(line.crcSent, v.crcReceived);
    TEST_ASSERT_EQUAL_HEX32(line.crcSent, v.crcCalculated);
    TEST_ASSERT_TRUE(v.sbcParityOk);
    TEST_ASSERT_EQUAL_UINT8(v.sbcCalculated, v.sbcValue);
    TEST_ASSERT_TRUE(v.stop == canfd::Stop::Complete);
}

void test_fd_frame_with_bit_rate_switch_and_crc21() {
    Frame f;
    f.brs = true; f.dlc = 11; // 20 data bytes: the CRC is CRC-21.
    f.esi = true;             // Recessive after BRS: no edge to resynchronise on at the switch.
    for (unsigned i = 0; i < 20; ++i) f.data.push_back(uint8_t(0xA0 + i));
    const Line line = one([&](Line &l) { l.fd(f); });
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
    CanFdView v;
    TEST_ASSERT_TRUE(CanFdView::of(result, 0, v));
    TEST_ASSERT_TRUE(v.brs && v.dataPhase && v.esi);
    TEST_ASSERT_EQUAL_UINT(20, v.length);
    TEST_ASSERT_EQUAL_UINT(20, v.count);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(f.data.data(), v.data, 20);
    TEST_ASSERT_EQUAL_UINT8(21, v.crcBits);
    TEST_ASSERT_EQUAL_HEX32(line.crcSent, v.crcReceived);
    TEST_ASSERT_EQUAL_HEX32(line.crcSent, v.crcCalculated);
}

void test_fd_wrong_stuff_count_crc_or_fixed_stuff_bit() {
    Frame f;
    f.dlc = 2; f.data = {0xDE, 0xAD};
    f.stuffCountAdd = 1; // One more than the stuff bits on the line, the CRC right for what is sent.
    decode(one([&](Line &l) { l.fd(f); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(0).flags);
    CanFdView v;
    TEST_ASSERT_TRUE(CanFdView::of(result, 0, v));
    TEST_ASSERT_TRUE(v.sbcParityOk);
    TEST_ASSERT_TRUE(v.sbcValue != v.sbcCalculated);
    TEST_ASSERT_EQUAL_HEX32(v.crcReceived, v.crcCalculated);

    f.stuffCountAdd = 0; f.crcXor = 0x00100;
    decode(one([&](Line &l) { l.fd(f); }));
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_BITS_HIGH(CheckFailed, result.event(0).flags);
    TEST_ASSERT_TRUE(CanFdView::of(result, 0, v));
    TEST_ASSERT_EQUAL_UINT8(v.sbcCalculated, v.sbcValue);
    TEST_ASSERT_TRUE(v.crcReceived != v.crcCalculated);

    f.crcXor = 0; f.badFixedStuff = true; // A form error before the stuff count: no CRC to compare.
    decode(one([&](Line &l) { l.fd(f); }));
    TEST_ASSERT_TRUE(result.count() >= 1);
    TEST_ASSERT_EQUAL_HEX8(CanFrame, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(Framing | NotChecked, result.event(0).flags);
}

// 8 Mbit/s data at 10 MS/s is under two points a bit: a frame with BRS ends at its BRS bit, the others decode.
void test_data_rate_too_fast_for_the_record() {
    CanOptions o = options();
    o.dataBitrate = 8000000;
    const Rational fs{10000000, 1};
    Frame f;
    f.dlc = 1; f.data = {0x5A};
    Line slow; // The same frames at 20 points a nominal bit: every level held half as long.
    {
        Line line;
        line.idle();
        f.brs = true;
        line.fd(f);
        line.idle();
        f.brs = false;
        line.fd(f);
        line.idle();
        for (size_t i = 0; i < line.levels.size(); i += 2) slow.levels.push_back(line.levels[i]);
    }
    decode(slow, o, fs);
    TEST_ASSERT_TRUE(result.count() >= 2);
    TEST_ASSERT_BITS_HIGH(FsLow | NotChecked, result.event(0).flags);
    CanFdView v;
    TEST_ASSERT_TRUE(CanFdView::of(result, 0, v));
    TEST_ASSERT_TRUE(v.fd && v.brs);
    TEST_ASSERT_TRUE(v.stop == canfd::Stop::DataClock);
    const unsigned last = result.count() - 1; // The frame without BRS needs no data clock.
    TEST_ASSERT_TRUE(CanFdView::of(result, last, v));
    TEST_ASSERT_TRUE(v.fd && !v.brs);
    TEST_ASSERT_EQUAL_HEX8(0x5A, v.data[0]);
    TEST_ASSERT_BITS_LOW(ErrorFlags | NotChecked, result.event(last).flags);
}

void test_invalid_configuration_is_refused() {
    CanDecoder decoder;
    CanOptions o = options();
    o.bitrate = 0;
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.samplePointPermille = 950;
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.dataBitrate = 250000; // Below the nominal rate.
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
    o = options();
    o.bitrate = 20000000; o.dataBitrate = 20000000; // One point a bit, and past the data-rate limit.
    TEST_ASSERT_FALSE(decoder.configure(o, Fs));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_crc_steps_match_the_published_check_values);
    RUN_TEST(test_classical_base_frame);
    RUN_TEST(test_extended_and_remote_frames);
    RUN_TEST(test_dlc_above_eight_carries_eight_bytes);
    RUN_TEST(test_two_frames_three_intermission_bits_apart);
    RUN_TEST(test_wrong_crc_missing_ack_and_form_error);
    RUN_TEST(test_six_equal_bits_are_a_stuff_error_with_its_error_flag);
    RUN_TEST(test_dominant_first_intermission_bit_is_an_overload);
    RUN_TEST(test_dominant_high_line);
    RUN_TEST(test_record_edges_cut_a_frame);
    RUN_TEST(test_fd_frame_at_the_nominal_rate);
    RUN_TEST(test_fd_frame_with_bit_rate_switch_and_crc21);
    RUN_TEST(test_fd_wrong_stuff_count_crc_or_fixed_stuff_bit);
    RUN_TEST(test_data_rate_too_fast_for_the_record);
    RUN_TEST(test_invalid_configuration_is_refused);
    return UNITY_END();
}
