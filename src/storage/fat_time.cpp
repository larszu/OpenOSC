#if defined(__arm__)
#include "ff.h"
#if defined(OPENOSC_APPLICATION)
#include "openosc/companion/link.hpp"
#include "openosc/platform/board.hpp"
#include <time.h>
#endif

extern "C" DWORD get_fattime() {
#if defined(OPENOSC_APPLICATION)
    using namespace openosc;
    const time_t seconds = companion::link().time(Board::milliseconds());
    struct tm utc{};
    if (seconds > 0 && gmtime_r(&seconds, &utc) && utc.tm_year >= 80 && utc.tm_year <= 207)
        return uint32_t(utc.tm_year - 80) << 25 | uint32_t(utc.tm_mon + 1) << 21 |
               uint32_t(utc.tm_mday) << 16 | uint32_t(utc.tm_hour) << 11 |
               uint32_t(utc.tm_min) << 5 | uint32_t(utc.tm_sec / 2);
#endif
    return 0; // Leave FAT timestamps unset until a clock has been synchronized.
}
#endif
