// DMX512 Detail (src/decode/table_text.cpp, GitHub #263): a packet's first row lists every slot of the
// packet, its CONT rows' too; a CONT row lists its own. The rows are built as DmxDecoder stores them:
// 255 + 255 + 2 slots for 512, one group, the later rows Continued.
#include "openosc/decode/protocols/dmx.hpp"
#include "openosc/decode/table_text.hpp"
#include <unity.h>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace openosc;
using namespace openosc::decoding;
using namespace openosc::decoding::protocols;

namespace {
ResultSet result;
Settings settings;

// A line decoded by DmxDecoder at 5 MS/s (20 points a bit), MARK = 1: what the instrument stores, with
// the packet's end flags on its last row only.
struct Line {
    static constexpr uint32_t Bit = 20;
    std::vector<uint8_t> levels;
    void hold(int level, uint32_t points) { levels.insert(levels.end(), points, uint8_t(level)); }
    void slot(uint8_t value, int stop = 1) { // 8N2, LSB first; `stop` the first stop bit's level.
        hold(0, Bit);
        for (unsigned i = 0; i < 8; ++i) hold((value >> i) & 1, Bit);
        hold(stop, Bit);
        hold(1, Bit);
    }
    void header() { hold(0, 25 * Bit); hold(1, 3 * Bit); slot(0x00); } // 100 us BREAK, 12 us MAB, NULL START code.
    uint32_t points() const { return uint32_t(levels.size()); }
};
void decode(const Line &line) {
    DmxDecoder decoder;
    TEST_ASSERT_TRUE(decoder.configure(false, Rational{5000000, 1}));
    result.reset(RecordKey{}, 0, Protocol::Dmx512);
    result.samplesPerSecond = Rational{5000000, 1};
    settings.protocol = Protocol::Dmx512;
    decoder.start(result, line.levels.front());
    std::vector<Transition> t;
    for (uint32_t i = 1; i < line.points(); ++i)
        if (line.levels[i] != line.levels[i - 1]) t.push_back({i, line.levels[i], 0});
    decoder.feed(t.data(), unsigned(t.size()), result);
    decoder.finish(line.points(), result);
}

// One packet of `slots` data slots, slot n holding (n * 7 + n / 256) & 0xFF (no
// two slots 256 apart alike), in rows of 255. The expected Detail
// lines below were computed from that rule by a script, not by hand.
void packet(unsigned slots, uint8_t group, uint32_t first) {
    unsigned done = 0;
    for (bool firstRow = true; firstRow || done < slots; firstRow = false) {
        const unsigned n = slots - done < 255 ? slots - done : 255;
        DecodeEvent e;
        e.kind = DmxPacket; e.first = first + done * 44; e.last = e.first + n * 44;
        e.field = 0x00u | (12u << 8); e.aux = 100u | uint32_t(group) << GroupShift;
        e.format = makeFormat(DecodeEvent::Bytes, 8);
        e.flags = firstRow ? 0 : DecodeEvent::Continued;
        if (n) {
            // A byte of 0xEE between the rows: the rows' slots need not follow each other in the pool, so
            // a slot past a row's end is read from the next row, never from the bytes after it.
            if (!firstRow) *result.pool(result.reserve(1)) = 0xEE;
            e.payload = result.reserve(n);
            e.count = uint8_t(n);
            for (unsigned k = 0; k < n; ++k) result.pool(e.payload)[k] = uint8_t((done + k + 1) * 7 + (done + k + 1) / 256);
        }
        TEST_ASSERT_TRUE(result.append(e));
        done += n;
        if (!n) break;
    }
}
void start() {
    result.reset(RecordKey{}, 0, Protocol::Dmx512);
    result.samplesPerSecond = Rational{1000000, 1};
    result.status = DecodeStatus::Done;
    result.samples = result.processed = 100000;
    settings.protocol = Protocol::Dmx512;
}
// Detail line `line` of event `index`, or "" past its last line.
const char *detail(unsigned index, unsigned line) {
    static TableText::Line text;
    if (!TableText::detail(result, index, settings, line, text)) text[0] = 0;
    return text;
}
// The first data line of event `index`: the line after the result line.
unsigned firstData(unsigned index) {
    for (unsigned line = 0; line < 40; ++line)
        if (!std::strncmp(detail(index, line), "result", 6)) return line + 1;
    TEST_FAIL_MESSAGE("no result line");
    return 0;
}
// The data line that starts with slot `slot` ("%03u").
const char *slotLine(unsigned index, unsigned slot) {
    const unsigned first = firstData(index);
    for (unsigned line = first; *detail(index, line); ++line) {
        char number[8];
        std::snprintf(number, sizeof number, "%03u ", slot);
        if (!std::strncmp(detail(index, line), number, 4)) return detail(index, line);
    }
    return "";
}
unsigned dataLines(unsigned index) {
    unsigned n = 0;
    for (unsigned line = firstData(index); *detail(index, line); ++line) ++n;
    return n;
}
} // namespace

void setUp() {}
void tearDown() {}

void test_first_row_lists_every_slot_of_the_packet() {
    start();
    packet(512, 1, 1000);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_NOT_NULL(std::strstr(detail(0, 5), "SC 00 slots 1-512 of 512"));
    TEST_ASSERT_EQUAL_UINT(64, dataLines(0)); // 512 slots, eight a line.
    TEST_ASSERT_EQUAL_STRING("001 07 0E 15 1C 23 2A 31 38  ....#*18", slotLine(0, 1));
    TEST_ASSERT_EQUAL_STRING("249 CF D6 DD E4 EB F2 F9 01  ........", slotLine(0, 249)); // Slots 249..256: across the first CONT row.
    TEST_ASSERT_EQUAL_STRING("505 D0 D7 DE E5 EC F3 FA 02  ........", slotLine(0, 505)); // Slots 505..512: the last row's two.
}

void test_cont_row_lists_its_own_slots() {
    start();
    packet(512, 1, 1000);
    TEST_ASSERT_NOT_NULL(std::strstr(detail(1, 5), "SC 00 slots 256-510 of 512"));
    TEST_ASSERT_EQUAL_UINT(32, dataLines(1)); // 255 slots.
    TEST_ASSERT_EQUAL_STRING("256 01 08 0F 16 1D 24 2B 32  .....$+2", slotLine(1, 256));
    TEST_ASSERT_NOT_NULL(std::strstr(detail(2, 5), "SC 00 slots 511-512 of 512"));
    TEST_ASSERT_EQUAL_UINT(1, dataLines(2));
}

void test_packets_do_not_run_into_each_other() {
    start();
    packet(300, 1, 1000);
    packet(10, 2, 60000);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_NOT_NULL(std::strstr(detail(0, 5), "SC 00 slots 1-300 of 300"));
    TEST_ASSERT_EQUAL_UINT(38, dataLines(0)); // 300 slots: 37 lines of eight and one of four.
    TEST_ASSERT_EQUAL_STRING("297 20 27 2E 35   '.5", slotLine(0, 297)); // The next packet's slots are not added.
    TEST_ASSERT_NOT_NULL(std::strstr(detail(2, 5), "SC 00 slots 1-10 of 10"));
    TEST_ASSERT_EQUAL_UINT(2, dataLines(2));
}

void test_short_packet_and_empty_packet() {
    start();
    packet(24, 1, 1000);
    packet(0, 2, 9000);
    TEST_ASSERT_NOT_NULL(std::strstr(detail(0, 5), "SC 00 slots 1-24 of 24"));
    TEST_ASSERT_EQUAL_UINT(3, dataLines(0));
    TEST_ASSERT_NOT_NULL(std::strstr(detail(1, 5), "SC 00 0 slots"));
    TEST_ASSERT_EQUAL_STRING("no data", detail(1, firstData(1)));
}

// 513 slots and the record's end inside a slot after them: LEN and CUT on the last row only. The first
// row's Detail describes the whole packet: its flags, its end and its length.
void test_first_row_carries_the_packet_end_flags() {
    Line line;
    line.hold(1, 100);
    line.header();
    for (unsigned i = 1; i <= 513; ++i) line.slot(uint8_t(i));
    line.hold(0, 4 * Line::Bit); // The START and three data bits of another slot.
    decode(line);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_EQUAL_STRING("ok", TableText::code(result, 0)); // The table is per row, unchanged.
    TEST_ASSERT_EQUAL_STRING("LEN", TableText::code(result, 2));
    TEST_ASSERT_EQUAL_STRING("flags: CUT CHECK", detail(0, 4));
    TEST_ASSERT_EQUAL_STRING("flags: CONT", detail(1, 4));
    TEST_ASSERT_EQUAL_STRING("flags: CUT CONT CHECK", detail(2, 4));
    char points[48];
    std::snprintf(points, sizeof points, "points 100..%lu Fs 5.00MS/s", static_cast<unsigned long>(result.event(2).last));
    TEST_ASSERT_EQUAL_STRING(points, detail(0, 2)); // To the packet's end, the last row's.
    TEST_ASSERT_EQUAL_UINT32(line.points(), result.event(2).last);
    TEST_ASSERT_NOT_NULL(std::strstr(detail(0, 1), "len 22.")); // 22.6 ms: BREAK, MAB and 514 slots.
    TEST_ASSERT_NOT_NULL(std::strstr(detail(1, 1), "len 11.")); // A CONT row: its own 255 slots.
    TEST_ASSERT_NOT_NULL(std::strstr(detail(0, 5), "SC 00 slots 1-512 of 512"));
    TEST_ASSERT_EQUAL_UINT(64, dataLines(0));
    TEST_ASSERT_EQUAL_STRING("505 F9 FA FB FC FD FE FF 00  ........", slotLine(0, 505));
}

// A stop bit at space in slot 300 ends a packet with FE on its second row; the next packet's rows are
// not part of it.
void test_first_row_carries_a_framing_error_of_a_later_row() {
    Line line;
    line.hold(1, 100);
    line.header();
    for (unsigned i = 1; i <= 299; ++i) line.slot(uint8_t(i));
    line.slot(0x2C, 0);
    line.hold(1, 300 * Line::Bit);
    line.header();
    line.slot(0x42);
    line.hold(1, 100);
    decode(line);
    TEST_ASSERT_EQUAL_UINT(3, result.count());
    TEST_ASSERT_EQUAL_STRING("ok", TableText::code(result, 0));
    TEST_ASSERT_EQUAL_STRING("FE", TableText::code(result, 1));
    TEST_ASSERT_EQUAL_STRING("flags: FRAMING", detail(0, 4));
    TEST_ASSERT_NOT_NULL(std::strstr(detail(0, 5), "SC 00 slots 1-299 of 299"));
    TEST_ASSERT_EQUAL_STRING("flags: OPEN", detail(2, 4)); // The next packet: idle at the record's end.
    char points[48];
    std::snprintf(points, sizeof points, "points 100..%lu Fs 5.00MS/s", static_cast<unsigned long>(result.event(1).last));
    TEST_ASSERT_EQUAL_STRING(points, detail(0, 2));
    TEST_ASSERT_EQUAL_STRING("297 29 2A 2B  )*+", slotLine(0, 297)); // Slot 300 and the rest are discarded.
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_first_row_lists_every_slot_of_the_packet);
    RUN_TEST(test_cont_row_lists_its_own_slots);
    RUN_TEST(test_packets_do_not_run_into_each_other);
    RUN_TEST(test_short_packet_and_empty_packet);
    RUN_TEST(test_first_row_carries_the_packet_end_flags);
    RUN_TEST(test_first_row_carries_a_framing_error_of_a_later_row);
    return UNITY_END();
}
