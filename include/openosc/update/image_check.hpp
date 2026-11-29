#pragma once
#include "openosc/update/image_file.hpp"
#include "openosc/update/package.hpp"
#include "ff.h"
#include <cstddef>

namespace openosc {
// The whole check of an image file, shared by Recovery (before it flashes) and by the SCPI upload (before
// it replaces a file): extension, header (a format 2 package's and its image's), trailer of a BIN, vectors,
// the CRC of the whole payload, a package's image CRC and each resource's CRC and font pack header.
class ImageCheck {
public:
    // `label` names the part being checked ("CHECKING FILE", "CHECKING FONTS").
    using Progress = void (*)(void* context, const char* label, uint32_t done, uint32_t total);
    static constexpr size_t MinBufferBytes = 256; // A font pack's header fits the first read.
    // `file` is open for reading at offset 0. `buffer` (>= MinBufferBytes) is the read scratch; `progress`
    // may be null. On success returns nullptr, `image` is the header (a BIN's is built from its trailer and
    // payload CRC), `package` the format 2 header (zero for the other formats: resourceCount 0) and
    // `payloadOffset` is 0 for a raw BIN. On failure returns the message and the outputs are unspecified.
    static const char* file(FIL& file, ImageFile::Kind kind, ImageHeader& image, PackageHeader& package,
                            uint32_t& payloadOffset, uint8_t* buffer, size_t bufferBytes, Progress progress,
                            void* context);
};
}
