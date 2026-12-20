#include "hle/fs_device.h"

namespace hle::fs {

bool HostFileSystemDevice::mount(std::string_view /*guest_root*/, std::string_view /*host_path*/) {
    // TODO: register guest->host mount mapping and normalize path separators/case rules.
    return false;
}

Status HostFileSystemDevice::nt_create_or_open(std::string_view /*guest_path*/, uint32_t /*desired_access*/,
                                               uint32_t /*disposition*/, FileHandle& /*out*/) {
    // TODO: resolve guest path, apply disposition semantics, open host handle.
    return 0xC0000001u; // STATUS_UNSUCCESSFUL placeholder
}

IoResult HostFileSystemDevice::nt_read(FileHandle /*handle*/, void* /*buffer*/, uint64_t /*length*/, uint64_t /*offset*/) {
    // TODO: positioned/stream reads, NtReadFileScatter support.
    return {0xC0000001u, 0};
}

IoResult HostFileSystemDevice::nt_write(FileHandle /*handle*/, const void* /*buffer*/, uint64_t /*length*/, uint64_t /*offset*/) {
    return {0xC0000001u, 0};
}

Status HostFileSystemDevice::nt_close(FileHandle /*handle*/) {
    // TODO: close and release tracked host handle.
    return 0xC0000001u;
}

} // namespace hle::fs