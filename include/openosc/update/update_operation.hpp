#pragma once
#include "openosc/update/image_file.hpp"
#include "openosc/update/package.hpp"
#include "openosc/display/display.hpp"
#include "ff.h"

namespace openosc {
// Recovery's update from a file: a raw BIN, a format 1 .OSC or a format 2 .OSC (its image and
// resources). inspect() checks the whole file; install() checks it again, requires the same file
// (image, resources and their places) and publishes the resources before it erases anything.
class UpdateOperation {
public:
    explicit UpdateOperation(Display& screen) : screen_(screen) {}
    bool inspect(const char* path);
    bool install(const char* path);
    bool installed(bool progress = false);
    const ImageHeader& image() const { return image_; }
    bool rawBinary() const { return payloadOffset_ == 0; }
    // The inspected file's format 2 header: resourceCount 0 for the other formats.
    const PackageHeader& package() const { return package_; }
    const char* error() const { return error_; }
private:
    bool validateFile(FIL& file);
    bool fail(const char* message);
    Display& screen_;
    ImageHeader image_{};
    PackageHeader package_{};
    uint32_t payloadOffset_ = sizeof(ImageHeader);
    ImageFile::Kind fileKind_ = ImageFile::Kind::Unsupported;
    bool inspected_ = false;
    const char* error_ = nullptr;
    alignas(16) uint8_t buffer_[4096];
};
}
