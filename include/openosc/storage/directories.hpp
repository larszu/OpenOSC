#pragma once
#include "ff.h"

namespace openosc::storage {
// `directory` and every missing parent, idempotently. Something that exists but is not a directory
// fails (FR_EXIST): nothing is removed or renamed. FR_OK when the whole chain is a directory.
FRESULT ensureDirectory(const char *directory);
// Ensure the /openosc tree exists. The factory loader's root directories are left in place.
FRESULT prepareLayout();
} // namespace openosc::storage
