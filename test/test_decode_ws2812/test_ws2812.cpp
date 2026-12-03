// WS2812 decoder (src/decode/protocols/ws2812.cpp) on a synthetic DIN line, 10 ns a point (100 MS/s).
// A bit here has the WS2812B datasheet's times: a 0 is 400 ns high and 850 ns low, a 1 is 800 ns high
// and 450 ns low; a reset is 60 us of low.
#include "openosc/decode/export/csv_stream.hpp"
#include "openosc/decode/protocols/ws2812.hpp"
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
constexpr uint16_t Problems = uint16_t(ErrorFlags | Ambiguous | NotChecked | FsLow) | uint16_t(DecodeEvent::Cut) |
                              uint16_t(DecodeEvent::Open);

// A line idling low. `unit`: nanoseconds a point.
struct Line {
    std::vector<uint8_t> levels;
    uint32_t unit = 10;
    void hold(int level, uint32_t ns) { levels.insert(levels.end(), ns / unit, uint8_t(level)); }
    void reset(uint32_t ns = 60000) { hold(0, ns); }
    void pulse(uint32_t high, uint32_t low) { hold(1, high); hold(0, low); }
    void bit(int value) { if (value) pulse(800, 450); else pulse(400, 850); }
    void bits(uint32_t value, unsigned count) { for (unsigned i = count; i-- > 0;) bit((value >> i) & 1); }
    void led(uint8_t green, uint8_t red, uint8_t blue) { bits(uint32_t(green) << 16 | uint32_t(red) << 8 | blue, 24); }
    uint32_t points() const { return uint32_t(levels.size()); }
    std::vector<Transition> transitions() const {
        std::vector<Transition> out;
        for (uint32_t i = 1; i < levels.size(); ++i)
            if (levels[i] != levels[i - 1]) out.push_back({i, levels[i], 0});
        return out;
    }
};

void decode(const Line &line) {
    Ws2812Decoder decoder;
    const Rational fs{1000000000u / line.unit, 1};
    TEST_ASSERT_TRUE(decoder.configure(fs));
    result.reset(RecordKey{}, 0, Protocol::Ws2812);
    result.samplesPerSecond = fs;
    decoder.start(result, line.levels.front());
    const auto t = line.transitions();
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}
void assertLed(unsigned index, unsigned number, uint8_t green, uint8_t red, uint8_t blue) {
    const auto &e = result.event(index);
    const uint8_t grb[] = {green, red, blue};
    TEST_ASSERT_EQUAL_HEX8(Ws2812Pixel, e.kind);
    TEST_ASSERT_EQUAL_UINT(number, Ws2812Decoder::led(e));
    TEST_ASSERT_EQUAL_UINT8(3, e.count);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(grb, result.pool(e.payload), 3);
}
// One LED made of 24 pulses of the same shape, between two resets: its bits and flags.
const DecodeEvent &same(uint32_t high, uint32_t low) {
    Line line;
    line.reset();
    for (unsigned i = 0; i < 24; ++i) line.pulse(high, low);
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    return result.event(0);
}
} // namespace

void setUp() {}
void tearDown() {}

void test_leds_in_two_refresh_cycles() {
    Line line;
    line.reset();
    line.led(0x12, 0x34, 0x56);
    line.led(0x00, 0xFF, 0x80);
    line.led(0xA5, 0x5A, 0x01);
    line.reset();
    line.led(0xC3, 0x3C, 0x0F);
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(4, result.count());
    assertLed(0, 1, 0x12, 0x34, 0x56); // Green, red, blue, each MSB first.
    assertLed(1, 2, 0x00, 0xFF, 0x80);
    assertLed(2, 3, 0xA5, 0x5A, 0x01);
    assertLed(3, 1, 0xC3, 0x3C, 0x0F); // The reset starts the count again.
    for (unsigned i = 0; i < 4; ++i) TEST_ASSERT_BITS_LOW(Problems, result.event(i).flags);
    TEST_ASSERT_EQUAL_UINT32(6000, result.event(0).first);          // The first rise.
    TEST_ASSERT_EQUAL_UINT32(6000 + 24 * 125, result.event(0).last); // The next LED's first rise.
    TEST_ASSERT_EQUAL_UINT32(6000 + 24 * 125, result.event(1).first);
}

// The older WS2812's own times: a 0 is 350 ns high and 800 ns low, a 1 is 700 ns high and 600 ns low.
void test_ws2812_times() {
    Line line;
    line.reset();
    for (unsigned i = 24; i-- > 0;) { if ((0x1234A5u >> i) & 1) line.pulse(700, 600); else line.pulse(350, 800); }
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    assertLed(0, 1, 0x12, 0x34, 0xA5);
    TEST_ASSERT_BITS_LOW(Problems, result.event(0).flags);
}

// 0.6 us of high or more is a 1. Inside 0.4 us +-150 ns and 0.8 us +-150 ns nothing is flagged; between
// the two (0.55..0.65 us) the bit is Ambiguous; under 0.25 us or over 0.95 us is a timing error.
void test_bit_value_by_the_high_time() {
    const struct { uint32_t high; bool one, ambiguous, timing; } cases[] = {
        {250, false, false, false}, {400, false, false, false}, {550, false, false, false}, {580, false, true, false},
        {600, true, true, false},   {620, true, true, false},   {650, true, false, false},  {800, true, false, false},
        {950, true, false, false},  {220, false, false, true},  {1000, true, false, true}};
    for (const auto &c : cases) {
        const auto &e = same(c.high, 1250 - c.high);
        TEST_ASSERT_EQUAL_HEX8(c.one ? 0xFF : 0x00, result.pool(e.payload)[0]);
        TEST_ASSERT_EQUAL_HEX8(c.one ? 0xFF : 0x00, result.pool(e.payload)[2]);
        TEST_ASSERT_EQUAL(c.ambiguous, (e.flags & Ambiguous) != 0);
        TEST_ASSERT_EQUAL(c.timing, (e.flags & SyncError) != 0);
    }
}

// A bit, rise to rise, is 1.25 us +-600 ns.
void test_bit_length_limits() {
    TEST_ASSERT_BITS_LOW(SyncError, same(400, 250).flags);   // 0.65 us.
    TEST_ASSERT_BITS_HIGH(SyncError, same(400, 220).flags);  // 0.62 us.
    TEST_ASSERT_BITS_LOW(SyncError, same(800, 1050).flags);  // 1.85 us.
    TEST_ASSERT_BITS_HIGH(SyncError, same(800, 1100).flags); // 1.90 us.
    TEST_ASSERT_BITS_HIGH(SyncError, same(800, 20000).flags); // 20 us of low: no reset, no bit.
    TEST_ASSERT_EQUAL_HEX8(0xFF, result.pool(result.event(0).payload)[1]); // The bits are still read.
}

void test_reset_length() {
    for (const uint32_t low : {49990u, 50000u, 60000u}) { // 50 us or more, to a point (10 ns).
        Line line;
        line.reset();
        line.led(1, 2, 3);
        line.hold(0, low - 450); // After the last bit's own low time.
        line.led(4, 5, 6);
        line.reset();
        decode(line);
        TEST_ASSERT_EQUAL_UINT(2, result.count());
        assertLed(1, 1, 4, 5, 6); // A new cycle.
    }
    Line line; // 40 us: the same cycle goes on.
    line.reset();
    line.led(1, 2, 3);
    line.hold(0, 40000);
    line.led(4, 5, 6);
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    assertLed(1, 2, 4, 5, 6);
    TEST_ASSERT_BITS_HIGH(SyncError, result.event(0).flags); // The bit before the gap was too long.
}

void test_led_cut_short_by_a_reset() {
    Line line;
    line.reset();
    line.led(1, 2, 3);
    line.bits(0xABCDE, 20); // Twenty of the second LED's bits.
    line.reset();
    line.led(4, 5, 6);
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    const auto &e = result.event(1);
    TEST_ASSERT_BITS_HIGH(Framing, e.flags);
    TEST_ASSERT_EQUAL_UINT(2, Ws2812Decoder::led(e));
    TEST_ASSERT_EQUAL_UINT(20, Ws2812Decoder::partialBits(e));
    TEST_ASSERT_EQUAL_UINT8(2, e.count); // The whole bytes.
    TEST_ASSERT_EQUAL_HEX8(0xAB, result.pool(e.payload)[0]);
    TEST_ASSERT_EQUAL_HEX8(0xCD, result.pool(e.payload)[1]);
    assertLed(2, 1, 4, 5, 6);
    TEST_ASSERT_BITS_LOW(Problems, result.event(2).flags);
}

void test_record_edges() {
    Line open; // Idle after the last LED, but no reset before the record ends.
    open.reset();
    open.led(1, 2, 3);
    open.hold(0, 10000);
    decode(open);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    assertLed(0, 1, 1, 2, 3);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Open, result.event(0).flags);
    TEST_ASSERT_BITS_LOW(DecodeEvent::Cut, result.event(0).flags);

    Line inside; // The record ends in the high time of a bit.
    inside.reset();
    inside.led(1, 2, 3);
    inside.bits(0x5, 4);
    inside.hold(1, 300);
    decode(inside);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    assertLed(0, 1, 1, 2, 3);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(1).flags);
    TEST_ASSERT_EQUAL_UINT(4, Ws2812Decoder::partialBits(result.event(1)));

    Line begins; // The record begins inside a cycle: where a LED starts is not known.
    begins.hold(0, 300);
    begins.bits(0x12345, 20);
    begins.reset();
    const uint32_t first = begins.points();
    begins.led(7, 8, 9);
    begins.reset();
    decode(begins);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    TEST_ASSERT_EQUAL_HEX8(Ws2812Fragment, result.event(0).kind);
    TEST_ASSERT_BITS_HIGH(DecodeEvent::Cut, result.event(0).flags);
    TEST_ASSERT_EQUAL_UINT32(30, result.event(0).first);
    assertLed(1, 1, 7, 8, 9);
    TEST_ASSERT_EQUAL_UINT32(first, result.event(1).first);

    Line fragment; // A trailing reset ends the first fragment even without a subsequent LED.
    fragment.hold(0, 300);
    fragment.pulse(400, 850);
    fragment.reset();
    decode(fragment);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    TEST_ASSERT_EQUAL_HEX8(Ws2812Fragment, result.event(0).kind);
    TEST_ASSERT_EQUAL_UINT32(70, result.event(0).last);
}

void test_sample_rate_limits() {
    Line line; // 10 MS/s: 0.4 us are four points.
    line.unit = 100;
    line.reset();
    for (unsigned i = 24; i-- > 0;) { if ((0x1234A5u >> i) & 1) line.pulse(800, 500); else line.pulse(400, 900); }
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
    assertLed(0, 1, 0x12, 0x34, 0xA5); // On clean edges it still reads.
    TEST_ASSERT_BITS_HIGH(FsLow, result.event(0).flags);
    Ws2812Decoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(Rational{12500000, 1}));
    TEST_ASSERT_FALSE(decoder.configure(Rational{4000000, 1}));  // Under two.
    TEST_ASSERT_FALSE(decoder.configure(Rational{0, 1}));
    TEST_ASSERT_FALSE(decoder.configure(Rational{1, 1u << 24}));
}

// Fs = m * 100 kHz; one point is 10000 ticks, so t ns are t * m ticks. An edge at T ticks is seen at the
// first point at or after it: ceil(T / 10000).
constexpr uint32_t TicksPerPoint = 10000;
uint32_t pointOf(uint64_t ticks) { return uint32_t((ticks + TicksPerPoint - 1) / TicksPerPoint); }
// Every phase of the edges against the points, without the closed form: is any 0 code (high up to
// 550 ns) measured at or over the 0.6 us decision, or any 1 code (from 650 ns) under it?
bool separatesAtEveryPhase(uint32_t m) {
    const uint32_t decision = pointOf(uint64_t(600) * m); // The fewest points of 0.6 us or more.
    for (uint32_t r = 0; r < TicksPerPoint; ++r) {
        const auto measured = [&](uint32_t ns) { return pointOf(r + uint64_t(ns) * m) - pointOf(r); };
        if (measured(550) >= decision || measured(650) < decision) return false;
    }
    return true;
}
// A reset, one LED whose 1s are 650 ns and 0s 550 ns high in 1.25 us bits, a reset; every edge `phase`
// ticks late. Decoded at m * 100 kHz.
void decodeLimits(uint32_t m, uint32_t phase, uint32_t value) {
    std::vector<Transition> edges;
    uint64_t at = phase + uint64_t(60000) * m;
    for (unsigned i = 24; i-- > 0;) {
        edges.push_back({pointOf(at), 1, 0});
        edges.push_back({pointOf(at + uint64_t((value >> i) & 1 ? 650 : 550) * m), 0, 0});
        at += uint64_t(1250) * m;
    }
    const uint32_t samples = pointOf(at + uint64_t(60000) * m);
    Ws2812Decoder decoder;
    const Rational fs{m * 100000u, 1};
    TEST_ASSERT_TRUE(decoder.configure(fs));
    result.reset(RecordKey{}, 0, Protocol::Ws2812);
    result.samplesPerSecond = fs;
    decoder.start(result, 0);
    decoder.feed(edges.data(), unsigned(edges.size()), result);
    decoder.finish(samples, result);
    TEST_ASSERT_EQUAL_UINT(1, result.count());
}
bool decodedAs(uint32_t value) {
    const auto &e = result.event(0);
    const uint8_t *grb = result.pool(e.payload);
    return e.count == 3 && (uint32_t(grb[0]) << 16 | uint32_t(grb[1]) << 8 | grb[2]) == value;
}

// FsLow is exactly the rates where some phase can misread a code at its limit (5 to 40 MS/s, 100 kHz
// apart), and the codes at their limits decode at every phase where it is not set.
void test_discrimination_quality() {
    for (uint32_t m = 50; m <= 400; ++m)
        TEST_ASSERT_EQUAL_MESSAGE(separatesAtEveryPhase(m), Ws2812Decoder::separates(Rational{m * 100000u, 1}), "Fs / 100 kHz");
    TEST_ASSERT_TRUE(Ws2812Decoder::separates(Rational{12400000, 1}));  // Under five points in 0.4 us.
    TEST_ASSERT_FALSE(Ws2812Decoder::separates(Rational{40000000, 3})); // 13.3 MS/s: over five.
    TEST_ASSERT_FALSE(Ws2812Decoder::separates(Rational{0, 1}));
    constexpr uint32_t Value = 0xA5C30F;
    for (const uint32_t m : {124u, 125u, 160u, 200u, 250u})
        for (uint32_t phase = 0; phase < TicksPerPoint; phase += 37) {
            decodeLimits(m, phase, Value);
            TEST_ASSERT_TRUE(decodedAs(Value));
            TEST_ASSERT_BITS_LOW(FsLow, result.event(0).flags);
        }
    for (const uint32_t m : {100u, 150u}) { // 10 and 15 MS/s: FsLow, and some phase reads a bit wrong.
        bool wrong = false;
        for (uint32_t phase = 0; phase < TicksPerPoint && !wrong; ++phase) {
            decodeLimits(m, phase, Value);
            TEST_ASSERT_BITS_HIGH(FsLow, result.event(0).flags);
            wrong = !decodedAs(Value);
        }
        TEST_ASSERT_TRUE(wrong);
    }
}

// What the table, Detail, the annotation strip and Save CSV make of a LED.
void test_table_and_csv_texts() {
    Settings settings;
    settings.protocol = Protocol::Ws2812;
    settings.channel = 1;
    TEST_ASSERT_EQUAL_UINT(2, settings.sources()); // The chosen channel is read: CH2.
    TEST_ASSERT_EQUAL_STRING("WS2812", Protocols::name(Protocol::Ws2812));
    Line line;
    line.reset();
    line.led(0x12, 0x34, 0x56);
    line.led(0x00, 0xFF, 0x80);
    line.reset();
    decode(line);
    TEST_ASSERT_EQUAL_UINT(2, result.count());
    result.status = DecodeStatus::Done;
    result.samples = result.processed = line.points();
    result.channel = 1;
    TableText::Line text;
    TableText::row(result, 1, TableText::unit(result), false, text);
    TEST_ASSERT_NOT_NULL(std::strstr(text, " 2    00 FF 80")); // The LED number, then green, red, blue.
    TEST_ASSERT_NOT_NULL(std::strstr(text, "ok"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 0, text));
    TEST_ASSERT_NOT_NULL(std::strstr(text, "WS2812 LED"));
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 5, text));
    TEST_ASSERT_EQUAL_STRING("LED 1  G 12 R 34 B 56", text);
    TEST_ASSERT_TRUE(TableText::detail(result, 0, settings, 6, text));
    TEST_ASSERT_EQUAL_STRING("RGB #341256  DIN CH2", text);
    char label[16];
    TableText::label(result, 1, label, sizeof label);
    TEST_ASSERT_EQUAL_STRING("2", label);
    DecodeEvent bad = result.event(0);
    bad.flags = SyncError;
    TEST_ASSERT_EQUAL_STRING("TIM", TableText::code(bad));

    RecordKey key;
    key.valid = true;
    DecodeEvent first = result.event(0);
    uint8_t grb[3];
    std::memcpy(grb, result.pool(first.payload), 3);
    result.reset(key, 0, Protocol::Ws2812); // The same LED under a valid record key.
    result.samplesPerSecond = Rational{100000000, 1};
    result.status = DecodeStatus::Done;
    result.samples = result.processed = line.points();
    first.payload = result.reserve(3);
    std::memcpy(result.pool(first.payload), grb, 3);
    TEST_ASSERT_TRUE(result.append(first));
    exporting::DecodeCsvStream stream;
    exporting::CsvContext context;
    context.lines[0].role = "DIN";
    context.lineCount = 1;
    TEST_ASSERT_TRUE(stream.begin(result, context)); // The descriptor readable: its kind named, its family the protocol's.
    std::string csv;
    uint8_t chunk[64];
    for (size_t n; (n = stream.read(chunk, sizeof chunk)) != 0;) csv.append(reinterpret_cast<const char *>(chunk), n);
    TEST_ASSERT_TRUE(stream.done());
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "# protocol=ws2812"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "ws2812_led"));
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), ",0001,16,")); // id_hex, id_bits.
    TEST_ASSERT_NOT_NULL(std::strstr(csv.c_str(), "12 34 56"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_leds_in_two_refresh_cycles);
    RUN_TEST(test_ws2812_times);
    RUN_TEST(test_bit_value_by_the_high_time);
    RUN_TEST(test_bit_length_limits);
    RUN_TEST(test_reset_length);
    RUN_TEST(test_led_cut_short_by_a_reset);
    RUN_TEST(test_record_edges);
    RUN_TEST(test_sample_rate_limits);
    RUN_TEST(test_discrimination_quality);
    RUN_TEST(test_table_and_csv_texts);
    return UNITY_END();
}
