#include "openosc/update/image_check.hpp"
#include "openosc/update/crc32.hpp"
#include "openosc/storage/font_pack_file.hpp"
#include <cstring>

namespace openosc {
namespace {
static_assert(sizeof(ImageHeader) >= sizeof(PackageHeader), "the first read holds a package header");
static_assert(ImageCheck::MinBufferBytes >= FontPackFile::MaxHeaderBytes);
// Format 2: its header, then the image header inside it.
const char* readPackage(FIL& file, uint32_t bytes, ImageHeader& image, PackageHeader& package, uint32_t& payloadOffset) {
    std::memcpy(&package, &image, sizeof package);
    ImageError result = PackageValidator::header(package, bytes);
    if (result != ImageError::None) return ImageValidator::message(result);
    UINT count = 0;
    if (f_lseek(&file, package.imageOffset) != FR_OK || f_read(&file, &image, sizeof image, &count) != FR_OK
        || count != sizeof image) return "CANNOT READ IMAGE FILE";
    result = ImageValidator::header(image, package.imageBytes);
    if (result != ImageError::None) return ImageValidator::message(result);
    payloadOffset = package.imageOffset + sizeof image;
    return nullptr;
}
// The program: its vectors and CRC (a raw BIN's against its board marker), and for format 2 the CRC
// of the whole image as the package lists it.
const char* checkPayload(FIL& file, ImageHeader& image, const PackageHeader& package, uint32_t payloadOffset,
                         uint8_t* buffer, size_t bufferBytes, ImageCheck::Progress progress, void* context) {
    UINT count = 0;
    const uint32_t bytes = f_size(&file);
    const bool raw = payloadOffset == 0;
    ImageTrailer trailer{};
    if (raw) {
        if (f_lseek(&file, bytes - sizeof trailer) != FR_OK
            || f_read(&file, &trailer, sizeof trailer, &count) != FR_OK || count != sizeof trailer)
            return "CANNOT READ BOARD MARKER";
        const ImageError result = ImageValidator::trailer(trailer, bytes);
        if (result != ImageError::None) return ImageValidator::message(result);
    }
    if (f_lseek(&file, payloadOffset) != FR_OK) return "CANNOT SEEK IMAGE PAYLOAD";
    Crc32 crc, whole;
    whole.update(&image, sizeof image);
    uint32_t position = 0;
    while (position < image.payloadBytes) {
        uint32_t chunk = image.payloadBytes - position;
        if (chunk > bufferBytes) chunk = uint32_t(bufferBytes);
        // A raw BIN carries its program CRC, so stop exactly where the program ends.
        if (raw && position < trailer.programBytes && chunk > trailer.programBytes - position)
            chunk = trailer.programBytes - position;
        if (f_read(&file, buffer, chunk, &count) != FR_OK || count != chunk)
            return "IMAGE FILE IS INCOMPLETE";
        if (!position) {
            uint32_t words[2];
            std::memcpy(words, buffer, sizeof words);
            const ImageError result = ImageValidator::vectors(image, words[0], words[1]);
            if (result != ImageError::None) return ImageValidator::message(result);
        }
        crc.update(buffer, count);
        whole.update(buffer, count);
        position += count;
        if (raw && position == trailer.programBytes && crc.value() != trailer.programCrc)
            return "FULL FILE CRC FAILED";
        if (progress) progress(context, "CHECKING FILE", position, image.payloadBytes);
    }
    if (raw) {
        image.payloadCrc = crc.value();
        image.headerCrc = ImageValidator::headerCrc(image);
    } else if (crc.value() != image.payloadCrc) return "FULL FILE CRC FAILED";
    if (package.format == PackageFormat && whole.value() != package.imageCrc) return "FULL FILE CRC FAILED";
    return nullptr;
}
// Each resource's CRC; a font pack's own header too (format 1 or 2: one some application can read).
const char* checkResources(FIL& file, const PackageHeader& package, uint8_t* buffer, size_t bufferBytes,
                           ImageCheck::Progress progress, void* context) {
    for (unsigned i = 0; i < package.resourceCount; ++i) {
        const PackageResource& resource = package.resources[i];
        if (f_lseek(&file, resource.offset) != FR_OK) return "CANNOT SEEK PACKAGE RESOURCE";
        Crc32 crc;
        for (uint32_t done = 0; done < resource.bytes;) {
            UINT count = 0;
            uint32_t chunk = resource.bytes - done;
            if (chunk > bufferBytes) chunk = uint32_t(bufferBytes);
            if (f_read(&file, buffer, chunk, &count) != FR_OK || count != chunk)
                return "PACKAGE RESOURCE IS INCOMPLETE";
            FontPackHeader header;
            if (!done && !FontPackFile::read(buffer, count, resource.bytes, header)) return "FONT PACK IS INVALID";
            crc.update(buffer, count);
            done += count;
            if (progress) progress(context, "CHECKING FONTS", done, resource.bytes);
        }
        if (crc.value() != resource.crc) return "PACKAGE RESOURCE CRC FAILED";
    }
    return nullptr;
}
}
const char* ImageCheck::file(FIL& file, ImageFile::Kind kind, ImageHeader& image, PackageHeader& package,
                             uint32_t& payloadOffset, uint8_t* buffer, size_t bufferBytes, Progress progress,
                             void* context) {
    if (bufferBytes < MinBufferBytes) return "CANNOT READ IMAGE FILE";
    UINT count = 0;
    const uint32_t bytes = f_size(&file);
    image = {};
    package = {};
    payloadOffset = sizeof image;
    if (f_read(&file, &image, sizeof image, &count) != FR_OK) return "CANNOT READ IMAGE FILE";
    if (kind == ImageFile::Kind::Package && PackageValidator::recognizes(image.magic, count)) {
        if (count < sizeof package) return ImageValidator::message(ImageError::Header);
        if (const char* error = readPackage(file, bytes, image, package, payloadOffset)) return error;
    } else {
        if (bytes > sizeof image + layout::MaxPayload) return "IMAGE FILE IS TOO LARGE";
        const ImageError result = ImageFile::decode(image, count, bytes, kind, payloadOffset);
        if (result != ImageError::None) return ImageValidator::message(result);
    }
    if (const char* error = checkPayload(file, image, package, payloadOffset, buffer, bufferBytes, progress, context))
        return error;
    return checkResources(file, package, buffer, bufferBytes, progress, context);
}
}
