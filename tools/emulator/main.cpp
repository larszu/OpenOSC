// Desktop emulator: the firmware's real views (ApplicationView, LVGL, fonts, i18n, theme.json parser)
// in an X11 window, driven by the PC keyboard. Multimeter readings are synthetic dmm::Result values and
// the scope shows a generated CH1 sine and CH2 square; nothing here talks to hardware.
// scripts/emulator.py builds and runs it.
//
//   emulator [--theme FILE]           open the window (3x scale); FILE is reloaded whenever it is saved
//   emulator --dump-theme FILE        write the stock theme as theme.json, a starting point, and exit
//   emulator [--theme FILE] --script KEYS --shot OUT.png
//                                     headless: apply comma-separated keys, write the screen, no window
#include "openosc/i18n/text.hpp"
#include "openosc/settings/theme_json.hpp"
#include "openosc/ui/application_view.hpp"
#include "openosc/ui/screens/meter_context.hpp"
#include <ArduinoJson.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace openosc;

namespace {
constexpr int Width = 320, Height = 240, Scale = 3;
uint16_t screens[2][Width * Height];
const uint16_t *front = screens[0];
mode_t outputMode;

void flush(lv_display_t *display, const lv_area_t *, uint8_t *data) {
    front = reinterpret_cast<const uint16_t *>(data);
    lv_display_flush_ready(display);
}

uint64_t nowUs() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    return uint64_t(duration_cast<microseconds>(steady_clock::now() - start).count());
}

// ---- PNG writer: stored (uncompressed) deflate blocks, so no zlib is needed. ----
uint32_t crc32(uint32_t crc, const uint8_t *data, size_t size) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}
void put32(std::vector<uint8_t> &out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
}
void chunk(std::vector<uint8_t> &out, const char *type, const std::vector<uint8_t> &data) {
    put32(out, uint32_t(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc32(0, out.data() + start, out.size() - start));
}
bool writeFile(FILE *file, const void *data, size_t bytes) {
    if (!file) return false;
    if (std::fwrite(data, 1, bytes, file) == bytes) return std::fclose(file) == 0;
    const int error = errno;
    std::fclose(file);
    errno = error;
    return false;
}
// A named output only replaces the destination after the complete file has been written.
template <class Writer> bool replaceFile(const char *path, Writer write) {
    struct stat existing{};
    mode_t permissions = outputMode;
    if (lstat(path, &existing) == 0) {
        if (!S_ISREG(existing.st_mode)) { errno = EINVAL; return false; }
        permissions = existing.st_mode & 0777;
    } else if (errno != ENOENT) return false;
    const std::string destination(path);
    const size_t slash = destination.rfind('/');
    std::string temporary = slash == std::string::npos ? "" : destination.substr(0, slash + 1);
    temporary += ".openosc-output-XXXXXX";
    const int fd = mkstemp(temporary.data());
    if (fd < 0) return false;
    FILE *file = fchmod(fd, permissions) == 0 ? fdopen(fd, "wb") : nullptr;
    if (file && write(file) && std::rename(temporary.c_str(), path) == 0) return true;
    const int error = errno;
    if (!file) close(fd);
    std::remove(temporary.c_str());
    errno = error;
    return false;
}
bool writePng(FILE *file) {
    if (!file) return false;
    std::vector<uint8_t> raw; // Filter byte 0, then RGB per row.
    raw.reserve(Height * (1 + Width * 3));
    for (int y = 0; y < Height; ++y) {
        raw.push_back(0);
        for (int x = 0; x < Width; ++x) {
            const uint16_t p = front[y * Width + x];
            raw.push_back(uint8_t((p >> 11) << 3));
            raw.push_back(uint8_t(((p >> 5) & 0x3F) << 2));
            raw.push_back(uint8_t((p & 0x1F) << 3));
        }
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1, b = 0; // Adler-32 of the raw data.
    for (uint8_t v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t at = 0; at < raw.size();) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        z.push_back(at + n == raw.size() ? 1 : 0);
        z.push_back(uint8_t(n)); z.push_back(uint8_t(n >> 8));
        z.push_back(uint8_t(~n)); z.push_back(uint8_t(~n >> 8));
        z.insert(z.end(), raw.begin() + long(at), raw.begin() + long(at + n));
        at += n;
    }
    put32(z, b << 16 | a);
    std::vector<uint8_t> header, png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    put32(header, Width); put32(header, Height);
    header.insert(header.end(), {8, 2, 0, 0, 0}); // 8-bit RGB.
    chunk(png, "IHDR", header);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    return writeFile(file, png.data(), png.size());
}

// ---- The multimeter: one function as the DMM controller would report it. ----
struct Mode {
    const char *name;
    dmm::Kind kind;
    Quantity quantity;
    const char *baseUnit; // Without prefix.
    double initial;       // SI.
    bool ranged, current;
};
constexpr Mode Modes[] = {
    {"V DC", dmm::Kind::Dc, Quantity::Voltage, "V", 12.345, true, false},
    {"V AC", dmm::Kind::Ac, Quantity::Voltage, "V", 230.1, true, false},
    {"Ohm", dmm::Kind::Resistance, Quantity::Resistance, "Ohm", 10600, true, false},
    {"Continuity", dmm::Kind::Continuity, Quantity::Resistance, "Ohm", 12.3, false, false},
    {"Diode", dmm::Kind::Diode, Quantity::Voltage, "V", 0.612, false, false},
    {"Capacitance", dmm::Kind::Capacitance, Quantity::Capacitance, "F", 10e-9, true, false},
    {"A DC", dmm::Kind::Dc, Quantity::Current, "A", 1.234, true, true},
    {"mV DC", dmm::Kind::Dc, Quantity::Voltage, "V", 0.1234, true, false},
};
constexpr unsigned ModeCount = sizeof Modes / sizeof *Modes;
enum ModeIndex { VDc, VAc, Ohm, Continuity, Diode, Capacitance, ADc, MvDc };
enum class KeyResult { Applied, Unrecognized, Quit };

// ---- The scope: a CH1 sine and a CH2 square, CH1 drifting so the trace moves. ----
constexpr unsigned Samples = 4096;

struct Emulator {
    ApplicationView view;
    Theme theme = Theme::defaults();
    ApplicationState state;
    dmm::Statistics statistics;
    dmm::History history;
    unsigned mode = VDc, display = 0, language = 0, shots = 0;
    double value[ModeCount];
    bool overload = false, held = false, jitter = true, dirty = true;
    unsigned face = 0; // MENU > Digits on the device: IBM, Mono, Segment (MeterStyles::Face).
    // MENU > Bar graph and Statistics on the device. With both off, the digital reading grows to 72/80 px.
    bool bar = true, stats = true;
    dmm::Result shown; // The last reading: the bar and the needle move towards it between readings.
    uint64_t lastReading = 0, lastFrame = 0;
    std::mt19937 random{1};
    // Scope.
    uint16_t samples[Samples]{};
    double phase = 0, cycles = 32;
    uint32_t sequence = 0;
    // theme.json.
    std::string themePath, shotDirectory = ".";
    int64_t themeTime = 0; // st_mtim in ns: saves within one second count.
    uint64_t lastThemePoll = 0;

    Emulator() {
        for (unsigned i = 0; i < ModeCount; ++i) value[i] = Modes[i].initial;
    }
    void rebuild() {
        i18n::select(uint8_t(language));
        view.build(theme);
        view.battery({4, true, false, false, false});
        view.measurement(state);
        restart();
    }
    void restart() { statistics.reset(); history = dmm::History(); dirty = true; lastFrame = 0; }
    bool meter() const { return state.mode == MeasurementMode::Multimeter; }

    // theme.json: parsed by the firmware's ThemeParser; a rejected file keeps the theme on screen.
    bool loadTheme(bool announce) {
        auto *file = std::fopen(themePath.c_str(), "rb");
        if (!file) {
            std::fprintf(stderr, "theme: cannot open %s: %s\n", themePath.c_str(), std::strerror(errno));
            if (announce) view.notify(Tooltip::Unavailable, "Cannot open theme.json", lv_tick_get());
            return false;
        }
        static char text[ThemeParser::MaxBytes + 2];
        const size_t bytes = std::fread(text, 1, sizeof text, file);
        const bool readError = std::ferror(file) != 0;
        std::fclose(file);
        const char *problem = nullptr;
        static char reason[96];
        if (readError) problem = "Cannot read theme.json";
        else if (bytes > ThemeParser::MaxBytes) problem = "theme.json is larger than 10240 bytes";
        else {
            static auto parsed = std::make_unique<Theme>();
            if (ThemeParser::parse(text, bytes, *parsed)) {
                theme = *parsed;
                bool icons = false;
                for (auto &screen : theme.elements) {
                    auto &icon = screen[unsigned(ElementId::Icon)];
                    icons |= icon.visible;
                    icon.visible = false;
                }
                if (icons) std::fputs("theme: external BMP icons are omitted from the preview and require validation on the device\n", stderr);
                rebuild();
                std::printf("theme: loaded %s\n", themePath.c_str());
                return true;
            }
            static DynamicJsonDocument document(32768);
            const auto error = deserializeJson(document, text, bytes);
            if (error) std::snprintf(reason, sizeof reason, "theme.json syntax error: %s", error.c_str());
            else std::snprintf(reason, sizeof reason, "theme.json rejected by the firmware parser");
            problem = reason;
        }
        std::fprintf(stderr, "theme: %s (previous theme kept)\n", problem);
        if (announce) view.notify(Tooltip::Unavailable, problem, lv_tick_get());
        return false;
    }
    void pollTheme() {
        if (themePath.empty()) return;
        const uint64_t now = nowUs();
        if (now - lastThemePoll < 400000) return;
        lastThemePoll = now;
        struct stat info{};
        if (stat(themePath.c_str(), &info)) return;
        const int64_t modified = int64_t(info.st_mtim.tv_sec) * 1000000000 + info.st_mtim.tv_nsec;
        if (modified == themeTime) return;
        themeTime = modified;
        loadTheme(true);
    }

    // The reading as text with an SI prefix and the digit layout of the meter's range.
    dmm::Result reading(double si) const {
        const Mode &m = Modes[mode];
        dmm::Result r;
        r.sequence = 1;
        r.kind = m.kind;
        r.range = m.ranged ? dmm::RangeMode::Auto : dmm::RangeMode::Unknown;
        r.currentInput = m.current;
        struct Prefix { double factor; const char *text; };
        static constexpr Prefix prefixes[] = {{1e6, "M"}, {1e3, "k"}, {1, ""}, {1e-3, "m"}, {1e-6, "u"}, {1e-9, "n"}};
        Prefix chosen = {1, ""};
        if (mode == MvDc) chosen = {1e-3, "m"};
        else if (m.quantity == Quantity::Resistance) chosen = std::fabs(si) >= 1e6 ? prefixes[0] : std::fabs(si) >= 1e3 ? prefixes[1] : prefixes[2];
        else if (m.quantity == Quantity::Capacitance)
            for (const auto &p : prefixes) { chosen = p; if (std::fabs(si) >= p.factor) break; }
        const double shown = si / chosen.factor;
        const double magnitude = std::fabs(shown);
        // The ZT703S ranges end at 2.5, 25, 250 and 2500 counts of the unit: the digit layout follows them.
        const int decimals = magnitude >= 250 ? 1 : magnitude >= 25 ? 2 : magnitude >= 2.5 ? 3 : 4;
        const double counts = std::round(magnitude * std::pow(10, decimals));
        std::snprintf(r.unit, sizeof r.unit, "%s%s", chosen.text, m.baseUnit);
        std::strcpy(r.rawUnit, r.unit);
        if (overload || !std::isfinite(counts) || counts > 99999) {
            std::strcpy(r.mainText, "OL");
            r.primary = {0, m.quantity, DataStatus::Overload};
            return r;
        }
        std::snprintf(r.mainText, sizeof r.mainText, "%.*f", decimals, shown);
        r.decimals = uint8_t(decimals);
        r.rawMagnitude = uint32_t(counts);
        r.primary = {si, m.quantity, DataStatus::Ok};
        return r;
    }

    void meterTick() {
        // About 3 readings a second, like the DMM controller.
        const uint64_t now = nowUs();
        if (!dirty && now - lastReading < 330000) return;
        lastReading = now;
        dirty = false;
        double si = value[mode];
        if (jitter && !held) si *= 1 + std::uniform_real_distribution<double>(-2e-4, 2e-4)(random);
        if (!held || !shown.sequence) shown = reading(si);
        if (!held) {
            if (shown.primary.status == DataStatus::Overload) history.overload(now);
            else { statistics.push(shown.primary); history.push(si, now); }
        }
        ui::MeterContext context;
        context.statistics = &statistics;
        context.history = &history;
        context.display = display;
        context.face = face;
        context.showBar = bar;
        context.showStatistics = stats;
        context.nowUs = now;
        view.multimeter(shown, held, DataStatus::Ok, context);
        view.multimeterStatus(shown, held, DataStatus::Ok);
    }

    void scopeTick() {
        // About 20 records a second; HOLD freezes the record on screen.
        const uint64_t now = nowUs();
        if (!dirty && (held || now - lastFrame < 50000)) return;
        lastFrame = now;
        dirty = false;
        if (!held || !sequence) {
            phase += 0.15;
            for (unsigned i = 0; i < Samples; ++i) {
                const double noise = jitter ? std::uniform_real_distribution<double>(-1.5, 1.5)(random) : 0;
                const auto ch1 = int8_t(std::lround(40 * std::sin(i * cycles * 2 * M_PI / Samples + phase) + noise));
                const auto ch2 = int8_t(i % 256 < 128 ? -35 : -75);
                samples[i] = uint8_t(ch1) | uint16_t(uint8_t(ch2)) << 8;
            }
            ++sequence;
        }
        scope::FrameMetadata metadata;
        metadata.samples = metadata.ring = Samples;
        metadata.samplesPerSecond = {2048000, 1};
        metadata.timebaseNs = 200000;
        metadata.sequence = sequence;
        metadata.triggered = true;
        metadata.layout = scope::Layout::Linear;
        for (auto &channel : metadata.channels) {
            channel.enabled = channel.calibrated = true;
            channel.voltsPerCode = .01;
            channel.millivoltsPerDivision = 500;
        }
        const uint16_t *banks[] = {samples, nullptr, nullptr, nullptr};
        view.capture(scope::FrameView(metadata, banks, Samples), held, 0, DataStatus::Ok);
    }

    void tick() {
        if (!meter()) { scopeTick(); return; }
        meterTick();
        // The device's fast path (DataDisplay, every 8 ms or so): the bar and the analog needle's motion.
        view.multimeterBar(shown, DataStatus::Ok, nullptr, lv_tick_get());
    }

    void select(unsigned next) {
        mode = next;
        overload = held = false;
        restart();
    }
    bool screenshot() {
        std::string path;
        FILE *file;
        do {
            char name[32];
            std::snprintf(name, sizeof name, "shot-%03u.png", shots++);
            path = shotDirectory + "/" + name;
            file = std::fopen(path.c_str(), "wbx");
        } while (!file && errno == EEXIST);
        if (!file) { std::fprintf(stderr, "screenshot: cannot open %s: %s\n", path.c_str(), std::strerror(errno)); return false; }
        tick();
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(nullptr);
        if (!writePng(file)) {
            std::fprintf(stderr, "screenshot: cannot write %s: %s\n", path.c_str(), std::strerror(errno));
            std::remove(path.c_str());
            return false;
        }
        std::printf("screenshot: %s\n", path.c_str());
        return true;
    }
    KeyResult key(const std::string &k) {
        if (k == "q" || k == "Escape") return KeyResult::Quit;
        if (k == "m") { state.mode = meter() ? MeasurementMode::Oscilloscope : MeasurementMode::Multimeter; held = false; rebuild(); }
        else if (k == "s") screenshot();
        else if (k == "l") { language = (language + 1) % i18n::languageCount(); rebuild(); }
        else if (k == "t" && !themePath.empty()) loadTheme(true);
        else if (k == "h") { held = !held; dirty = true; }
        else if (k == "j") jitter = !jitter;
        else if (!meter()) {
            if (k == "Up") cycles = std::min(512.0, cycles * 1.25);
            else if (k == "Down") cycles = std::max(2.0, cycles / 1.25);
            else return KeyResult::Unrecognized;
            dirty = true;
        }
        else if (k == "F1" || k == "1") select(mode == VDc ? VAc : VDc);
        else if (k == "F2" || k == "2") select(mode == Ohm ? Continuity : mode == Continuity ? Diode : mode == Diode ? Capacitance : Ohm);
        else if (k == "F3" || k == "3") select(ADc);
        else if (k == "F4" || k == "4") select(MvDc);
        else if (k == "Up") { value[mode] *= 1.25; dirty = true; }
        else if (k == "Down") { value[mode] /= 1.25; dirty = true; }
        else if (k == "o") { overload = !overload; dirty = true; }
        else if (k == "d") { display = (display + 1) % 4; dirty = true; }
        else if (k == "f") { face = (face + 1) % ui::MeterStyles::Faces; dirty = true; }
        else if (k == "b") { bar = !bar; dirty = true; }
        else if (k == "a") { stats = !stats; dirty = true; }
        else if (k == "r") restart();
        else return KeyResult::Unrecognized;
        return KeyResult::Applied;
    }
};

std::string keyName(KeySym sym) {
    switch (sym) {
    case XK_F1: return "F1";
    case XK_F2: return "F2";
    case XK_F3: return "F3";
    case XK_F4: return "F4";
    case XK_Up: return "Up";
    case XK_Down: return "Down";
    case XK_Escape: return "Escape";
    default: break;
    }
    const char *name = XKeysymToString(sym);
    return name ? name : "";
}

int window(Emulator &emulator, lv_display_t *display) {
    Display *x = XOpenDisplay(nullptr);
    if (!x) { std::fputs("No X display: set DISPLAY, or use --script/--shot\n", stderr); return 2; }
    const int screen = DefaultScreen(x);
    Visual *visual = DefaultVisual(x, screen);
    if (DefaultDepth(x, screen) != 24 || visual->c_class != TrueColor ||
        visual->red_mask != 0xFF0000 || visual->green_mask != 0x00FF00 || visual->blue_mask != 0x0000FF) {
        std::fputs("Needs an X11 display with 24-bit RGB TrueColor\n", stderr);
        XCloseDisplay(x);
        return 2;
    }
    const Window w = XCreateSimpleWindow(x, RootWindow(x, screen), 0, 0, Width * Scale, Height * Scale, 0, 0, 0);
    XStoreName(x, w, "OpenOSC emulator - m scope/meter, F1-F4 or 1-4 function, Up/Down, o OL, h HOLD, d display, f digits, b bar, a stats, l language, s screenshot, q quit");
    XSizeHints hints{};
    hints.flags = PMinSize | PMaxSize;
    hints.min_width = hints.max_width = Width * Scale;
    hints.min_height = hints.max_height = Height * Scale;
    XSetWMNormalHints(x, w, &hints);
    Atom close = XInternAtom(x, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(x, w, &close, 1);
    XSelectInput(x, w, KeyPressMask | ExposureMask);
    XMapWindow(x, w);
    const GC gc = DefaultGC(x, screen);
    static uint32_t pixels[Width * Scale * Height * Scale];
    XImage *image = XCreateImage(x, visual, 24, ZPixmap, 0, reinterpret_cast<char *>(pixels), Width * Scale, Height * Scale, 32, 0);
    if (!image || image->bits_per_pixel != 32) {
        std::fputs("Cannot create the X11 image buffer\n", stderr);
        if (image) { image->data = nullptr; XDestroyImage(image); }
        XCloseDisplay(x);
        return 2;
    }

    uint64_t lastTick = nowUs();
    for (bool running = true; running;) {
        while (running && XPending(x)) {
            XEvent event;
            XNextEvent(x, &event);
            if (event.type == KeyPress) running = emulator.key(keyName(XLookupKeysym(&event.xkey, 0))) != KeyResult::Quit;
            else if (event.type == ClientMessage && Atom(event.xclient.data.l[0]) == close) running = false;
        }
        const uint64_t now = nowUs();
        lv_tick_inc(uint32_t((now - lastTick) / 1000));
        lastTick = now - (now - lastTick) % 1000;
        emulator.pollTheme();
        emulator.tick();
        emulator.view.service(lv_tick_get());
        lv_timer_handler();
        lv_refr_now(display);
        for (int y = 0; y < Height * Scale; ++y)
            for (int xPos = 0; xPos < Width * Scale; ++xPos) {
                const uint16_t p = front[(y / Scale) * Width + xPos / Scale];
                pixels[y * Width * Scale + xPos] = uint32_t((p >> 11) << 3) << 16 | uint32_t(((p >> 5) & 0x3F) << 2) << 8 | uint32_t((p & 0x1F) << 3);
            }
        XPutImage(x, w, gc, image, 0, 0, 0, 0, Width * Scale, Height * Scale);
        XFlush(x);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    image->data = nullptr; // Static storage, not XDestroyImage's to free.
    XDestroyImage(image);
    XCloseDisplay(x);
    return 0;
}

int headless(Emulator &emulator, lv_display_t *display, const std::string &script, const char *shot) {
    size_t start = 0;
    while (start <= script.size()) {
        const size_t end = script.find(',', start);
        const std::string k = script.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!k.empty()) {
            const auto result = emulator.key(k);
            if (result == KeyResult::Quit) break;
            if (result == KeyResult::Unrecognized) {
                std::fprintf(stderr, "Unknown key for the current screen: %s\n", k.c_str());
                return 2;
            }
        }
        emulator.tick();
        if (end == std::string::npos) break;
        start = end + 1;
    }
    emulator.dirty = true;
    for (int i = 0; i < 100; ++i) { lv_tick_inc(20); emulator.tick(); } // 2 s: the needle settles.
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(display);
    if (!replaceFile(shot, writePng)) {
        std::fprintf(stderr, "Cannot write %s: %s\n", shot, std::strerror(errno));
        return 2;
    }
    std::printf("%s: %s\n", shot, emulator.meter() ? Modes[emulator.mode].name : "Scope");
    return 0;
}

int dumpTheme(const char *path) {
    static char text[ThemeParser::MaxBytes + 1];
    const size_t bytes = ThemeJson::encode(Theme::defaults(), text, sizeof text);
    if (!bytes) { std::fputs("theme: encode failed\n", stderr); return 2; }
    if (!replaceFile(path, [bytes](FILE *file) { return writeFile(file, text, bytes); })) {
        std::fprintf(stderr, "theme: cannot write %s: %s\n", path, std::strerror(errno));
        return 2;
    }
    std::printf("theme: stock theme written to %s (%zu bytes)\n", path, bytes);
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0); // Status lines appear at once, also through a pipe.
    const mode_t mask = umask(0);
    umask(mask);
    outputMode = 0666 & ~mask;
    std::string script;
    const char *shot = nullptr, *dump = nullptr, *themePath = nullptr, *shotDirectory = nullptr;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--script")) script = argv[i + 1];
        else if (!std::strcmp(argv[i], "--shot")) shot = argv[i + 1];
        else if (!std::strcmp(argv[i], "--dump-theme")) dump = argv[i + 1];
        else if (!std::strcmp(argv[i], "--theme")) themePath = argv[i + 1];
        else if (!std::strcmp(argv[i], "--shots")) shotDirectory = argv[i + 1];
    }
    if (dump) return dumpTheme(dump);
    lv_init();
    auto *display = lv_display_create(Width, Height);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, screens[0], screens[1], sizeof screens[0], LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, flush);
    static Emulator emulator;
    emulator.state.mode = MeasurementMode::Multimeter;
    if (shotDirectory) emulator.shotDirectory = shotDirectory;
    emulator.rebuild();
    if (themePath) {
        emulator.themePath = themePath;
        struct stat info{};
        if (!stat(themePath, &info)) emulator.themeTime = int64_t(info.st_mtim.tv_sec) * 1000000000 + info.st_mtim.tv_nsec;
        if (!emulator.loadTheme(!shot) && shot) return 2;
    }
    return shot ? headless(emulator, display, script, shot) : window(emulator, display);
}
