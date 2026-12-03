#pragma once
#include "ff.h"

namespace openosc::storage {
// `directory` and every missing parent, idempotently. Something that exists but is not a directory
// fails (FR_EXIST): nothing is removed or renamed. FR_OK when the whole chain is a directory.
FRESULT ensureDirectory(const char *directory);
enum class DirectorySet { Application, Complete };
// Prepare the directories the application needs at boot, or the complete tree after formatting.
FRESULT prepareLayout(DirectorySet directories);
} // namespace openosc::storage
