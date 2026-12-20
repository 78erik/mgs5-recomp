#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace hle::fs {

// Minimal status modeled after NTSTATUS-style results (exact values TBD by runtime).
using Status = uint32_t;

struct IoResult {
    Status status = 0;
    uint64_t bytes = 0;
    // TODO: information codes (e.g. FILE_OPENED/CREATED), async/overlapped state.
};

struct FileHandle {
    uint64_t value = 0;
    explicit operator bool() const { return value != 0; }
};

// Abstraction over host-backed device/path mounts for Xbox 360 VFS.
// Expected to service NtCreateFile/NtOpenFile/NtReadFile/NtWriteFile/NtClose/etc.
class IFileSystemDevice {
public:
    virtual ~IFileSystemDevice() = default;

    // Mount guest device/path prefix (e.g. game:, d:, cache:, title/update/content) to host path.
    virtual bool mount(std::string_view guest_root, std::string_view host_path) = 0;

    virtual Status nt_create_or_open(std::string_view guest_path, uint32_t desired_access,
                                     uint32_t disposition, FileHandle& out) = 0;
    virtual IoResult nt_read(FileHandle handle, void* buffer, uint64_t length, uint64_t offset) = 0;
    virtual IoResult nt_write(FileHandle handle, const void* buffer, uint64_t length, uint64_t offset) = 0;
    virtual Status nt_close(FileHandle handle) = 0;

    // TODO: NtQueryInformationFile, NtQueryDirectoryFile, NtQueryVolumeInformationFile,
    // NtSetInformationFile, NtReadFileScatter, NtFlushBuffersFile, STFS/XContent mounting.
};

// Default host-backed stub implementation.
class HostFileSystemDevice final : public IFileSystemDevice {
public:
    bool mount(std::string_view guest_root, std::string_view host_path) override;
    Status nt_create_or_open(std::string_view guest_path, uint32_t desired_access,
                             uint32_t disposition, FileHandle& out) override;
    IoResult nt_read(FileHandle handle, void* buffer, uint64_t length, uint64_t offset) override;
    IoResult nt_write(FileHandle handle, const void* buffer, uint64_t length, uint64_t offset) override;
    Status nt_close(FileHandle handle) override;
};

} // namespace hle::fs