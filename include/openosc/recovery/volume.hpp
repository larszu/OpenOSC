#pragma once
#include "openosc/storage/fat/checker.hpp"
#include "openosc/storage/filesystem.hpp"
#include <cstddef>

namespace openosc {
// Recovery's volume before an action that reads or writes one /openosc branch (UPDATE for an install,
// BACKUP for the factory backup), each failure told apart: the NOR or its block device is unavailable;
// FatFs does not mount the volume; the branch is missing and cannot be created, either for lack of a
// free cluster (DiskFull) or for another FatFs reason (BranchMissing). A full volume with an existing
// update directory can still list its images.
class RecoveryVolume {
public:
    enum class Status : uint8_t { Ready, NorUnavailable, NeedsRepair, MountFailed, BranchMissing, DiskFull };
    struct Result {
        Status status = Status::Ready;
        FRESULT code = FR_OK;
    };
    static Result open(Filesystem& fs, bool storageReady, const char* branch, const fat::Report& report);
    static const char* title(Status status);
    // The detail line of a failure; `norError` names the NOR's own failure (NorFlash::error).
    static void detail(const Result& result, const char* branch, const char* norError, char* output, size_t size);
};
} // namespace openosc
