#include "openosc/application/firmware_upload.hpp"
#include "openosc/storage/layout.hpp"
#include "openosc/storage/open_readers.hpp"
#include "openosc/settings/json_workspace.hpp"
#include "openosc/update/image_check.hpp"
#include "openosc/platform/watchdog.hpp"
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

namespace openosc {
FIL FirmwareUpload::file_{};
char FirmwareUpload::name_[NameBytes]{}, FirmwareUpload::temporary_[PathBytes]{}, FirmwareUpload::final_[PathBytes]{},
    FirmwareUpload::aside_[PathBytes]{};
void FirmwareUpload::cancel() {
    if (!open_) return;
    f_close(&file_); f_unlink(temporary_);
    open_ = abandoned_ = false; owner_ = nullptr;
}
bool FirmwareUpload::path(const char *name, char *out, size_t size) {
    const int length = std::snprintf(out, size, "%s/%s", storage::Layout::Update, name);
    return length > 0 && size_t(length) < size;
}
int FirmwareUpload::write(const void *owner, const char *name, uint32_t offset, const uint8_t *data, size_t size) {
    service();
    if (!offset) {
        if (open_ && owner_ != owner) return -221;
        cancel();
        if (!fs_.mounted()) return -200;
        if (!path(name, final_, sizeof final_)) return -224;
        std::snprintf(temporary_, sizeof temporary_, "%s.TMP", final_);
        std::snprintf(aside_, sizeof aside_, "%s.OLD", final_);
        if (f_open(&file_, temporary_, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -200;
        open_ = true; owner_ = owner; written_ = 0; crc_ = Crc32(); std::strcpy(name_, name);
    } else if (!open_ || owner_ != owner || offset != written_ || std::strcmp(name, name_)) {
        if (owner_ == owner) cancel();
        return -222;
    }
    UINT done = 0;
    if (f_write(&file_, data, UINT(size), &done) != FR_OK || done != size) { cancel(); return -200; } // Also a full volume.
    crc_.update(data, size); written_ += uint32_t(size);
    return 0;
}
// The completed .TMP is checked as Recovery checks a file before it flashes it (ImageCheck: a format 2
// package's image and resources too). The scratch is the JSON text workspace (SRAM4, free outside a JSON
// file operation): the image header, the package header, then the read buffer, so none takes stack or new
// RAM. file_ is closed here and is reused for the read.
int FirmwareUpload::check() {
    JsonWorkspace::Text text;
    if (!text) return -200;
    void *space = text.data();
    size_t room = JsonWorkspace::Text::capacity();
    static_assert(alignof(PackageHeader) <= alignof(ImageHeader) && sizeof(ImageHeader) % alignof(PackageHeader) == 0);
    static_assert(JsonWorkspace::TextCapacity >= sizeof(ImageHeader) + alignof(ImageHeader) - 1 + sizeof(PackageHeader) + 4096,
                  "the upload check takes its headers and a 4 KiB read buffer from the JSON text workspace");
    ImageHeader *image = new (std::align(alignof(ImageHeader), sizeof(ImageHeader), space, room)) ImageHeader{};
    PackageHeader *package = new (image + 1) PackageHeader{};
    uint8_t *buffer = reinterpret_cast<uint8_t *>(package + 1);
    const size_t bufferBytes = room - sizeof(ImageHeader) - sizeof(PackageHeader);
    if (f_open(&file_, temporary_, FA_READ) != FR_OK) return -200;
    uint32_t payloadOffset = 0;
    // The extension is the name's: .TMP says nothing about the kind.
    const char *error = ImageCheck::file(file_, ImageFile::kind(final_), *image, *package, payloadOffset, buffer,
        bufferBytes, [](void *, const char *, uint32_t, uint32_t) { Watchdog::progress(); }, nullptr);
    const bool closed = f_close(&file_) == FR_OK;
    return error ? -230 : closed ? 0 : -200; // -230: the file is not a whole image of this board.
}
int FirmwareUpload::end(const void *owner, uint32_t &bytes, uint32_t &crc) {
    service();
    if (!open_ || owner_ != owner) return -221;
    // FatFs does not lock: the image is not replaced while a wireless download, the only reader that can
    // open a file in /openosc/UPDATE, has a file open. The upload stays open: END? may be sent again.
    if (storage::updateReaders) return -221;
    const FRESULT closed = f_close(&file_);
    open_ = false; owner_ = nullptr;
    const int code = closed == FR_OK ? check() : -200;
    if (code) { f_unlink(temporary_); return code; } // The existing file stays.
    // The existing <name> moves aside to <name>.OLD and is removed only once the new file holds the name:
    // a failed rename puts it back, and if even that fails it survives as <name>.OLD.
    FRESULT aside = f_rename(final_, aside_);
    if (aside == FR_EXIST) { f_unlink(aside_); aside = f_rename(final_, aside_); } // A stale .OLD beside <name>.
    if (aside != FR_OK && aside != FR_NO_FILE) { f_unlink(temporary_); return -200; }
    if (f_rename(temporary_, final_) != FR_OK) {
        if (aside == FR_OK) f_rename(aside_, final_);
        f_unlink(temporary_);
        return -200;
    }
    f_unlink(aside_); // The new file holds the name: no older copy is needed, a stale one included.
    bytes = written_; crc = crc_.value();
    return 0;
}
} // namespace openosc
