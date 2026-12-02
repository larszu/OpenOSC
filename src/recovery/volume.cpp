#include "openosc/recovery/volume.hpp"
#include "openosc/storage/directories.hpp"
#include <cstdio>

namespace openosc {
RecoveryVolume::Result RecoveryVolume::open(Filesystem& fs, bool storageReady, const char* branch, const fat::Report& report) {
    if (!storageReady) return {Status::NorUnavailable, FR_NOT_READY};
    // An invalid chain can make a live cluster look free. Update and backup both write to the volume.
    if (report.blocked()) return {Status::NeedsRepair, FR_INT_ERR};
    if (!fs.mount(false)) return {Status::MountFailed, fs.result()};
    const FRESULT prepared = storage::ensureDirectory(branch);
    if (prepared == FR_OK) return {};
    // f_mkdir's FR_DENIED is a full volume (or a full parent directory): full only with no free cluster.
    const bool full = prepared == FR_DENIED && fs.refreshFree() && !fs.freeBytes();
    return {full ? Status::DiskFull : Status::BranchMissing, prepared};
}
const char* RecoveryVolume::title(Status status) {
    switch (status) {
    case Status::Ready: return nullptr;
    case Status::NorUnavailable: return "STORAGE ERROR";
    case Status::NeedsRepair: return "FAT REPAIR REQUIRED";
    case Status::MountFailed: return "FAT MOUNT FAILED";
    case Status::BranchMissing: return "FAT ERROR";
    case Status::DiskFull: return "DISK FULL";
    }
    return "FAT ERROR";
}
void RecoveryVolume::detail(const Result& r, const char* branch, const char* norError, char* output, size_t size) {
    if (!output || !size) return;
    switch (r.status) {
    case Status::Ready: output[0] = 0; return;
    case Status::NorUnavailable: std::snprintf(output, size, "%s", norError ? norError : "NOR NOT AVAILABLE"); return;
    case Status::NeedsRepair: std::snprintf(output, size, "RUN CHECK / REPAIR FAT."); return;
    case Status::MountFailed: std::snprintf(output, size, "FATFS ERROR %d. RUN CHECK / REPAIR FAT.", int(r.code)); return;
    case Status::BranchMissing: std::snprintf(output, size, "CANNOT CREATE %s (FATFS %d)", branch ? branch : "", int(r.code)); return;
    case Status::DiskFull: std::snprintf(output, size, "NO SPACE FOR %s. DELETE FILES ON PC.", branch ? branch : ""); return;
    }
}
} // namespace openosc
