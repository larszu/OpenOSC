#pragma once
#include <cstdint>

namespace openosc::companion {
// Reserve time between captures. Even a stuck transfer must give the ADC its next turn.
class CaptureWindow {
public:
    bool defer(uint32_t now, bool work, bool streaming) {
        if (open_) {
            if (!released_ && work && (!serviced_ || uint32_t(now - started_) < WindowMs)) return true;
            open_ = false;
            return false; // The first call after the window always gives the ADC a turn.
        }
        if (!work || (granted_ && uint32_t(now - started_) < (streaming ? StreamIntervalMs : IdleIntervalMs))) return false;
        open_ = true;
        released_ = serviced_ = false;
        return true;
    }
    // A render-idle capture restart can reserve a window before the foreground wire poll.
    // The budget and the interval both start when that poll gets the bus. Later polls share it.
    void service(uint32_t now) {
        if (open_ && !released_ && !serviced_) {
            started_ = now;
            granted_ = serviced_ = true;
        }
    }
    void release() { released_ = true; }
private:
    // Several short exchanges can share a window before the next capture.
    static constexpr uint32_t WindowMs = 12, StreamIntervalMs = 24, IdleIntervalMs = 120;
    uint32_t started_ = 0;
    bool open_ = false, granted_ = false, serviced_ = false, released_ = false;
};
}
