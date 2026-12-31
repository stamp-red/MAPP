#pragma once

#include "mapp/project.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mapp::detail {
// A session spans many short SQLite transactions. Never hold a SQLite write transaction
// open between edits, and never decide ownership based on the age of a file or a PID.
class WriterLease {
  public:
    WriterLease() = default;
    WriterLease(const WriterLease&) = delete;
    WriterLease& operator=(const WriterLease&) = delete;

#ifdef _WIN32
    void acquire(const std::filesystem::path& file) {
        handle = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw ProjectError{};
        // Windows locks are mandatory. Reserve one byte at 2^62, beyond both SQLite's
        // locking range and its maximum database size. Locking does not extend the file.
        region.OffsetHigh = 0x40000000;
        if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                        &region)) {
            if (GetLastError() == ERROR_LOCK_VIOLATION)
                throw ProjectWriterBusy{};
            throw ProjectError{};
        }
        locked = true;
    }

    bool owns(const std::filesystem::path& file) const {
        BY_HANDLE_FILE_INFORMATION held{};
        if (!locked || !GetFileInformationByHandle(handle, &held))
            return false;
        const auto candidate =
            CreateFileW(file.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (candidate == INVALID_HANDLE_VALUE)
            return false;
        const bool same = matches(candidate, held);
        CloseHandle(candidate);
        return same;
    }

    // SQLite and the lease deny deletion while open. After SQLite closes, exchange the
    // lease for an exclusive delete handle. Never remove by name after the exchange.
    bool remove(const std::filesystem::path& file) {
        BY_HANDLE_FILE_INFORMATION held{};
        if (!locked || !GetFileInformationByHandle(handle, &held))
            return false;
        CloseHandle(handle);
        locked = false;
        handle = CreateFileW(file.c_str(), DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        FILE_DISPOSITION_INFO disposition{TRUE};
        return handle != INVALID_HANDLE_VALUE && matches(handle, held) &&
               SetFileInformationByHandle(handle, FileDispositionInfo, &disposition,
                                          sizeof(disposition));
    }

    ~WriterLease() {
        if (locked)
            UnlockFileEx(handle, 0, 1, 0, &region);
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }

  private:
    static bool matches(HANDLE candidate, const BY_HANDLE_FILE_INFORMATION& held) {
        BY_HANDLE_FILE_INFORMATION info{};
        return GetFileInformationByHandle(candidate, &info) &&
               !(info.dwFileAttributes &
                 (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
               info.nNumberOfLinks == 1 && info.dwVolumeSerialNumber == held.dwVolumeSerialNumber &&
               info.nFileIndexHigh == held.nFileIndexHigh &&
               info.nFileIndexLow == held.nFileIndexLow;
    }
    HANDLE handle = INVALID_HANDLE_VALUE;
    OVERLAPPED region{};
    bool locked = false;
#else
    void acquire(const std::filesystem::path& file) {
        // A separate descriptor on the database can disturb SQLite's POSIX locks. Lock
        // an empty sibling directory instead. Resolve aliases and refuse hard links
        // because different directories would also give SQLite different journals.
        std::error_code error;
        const auto path = std::filesystem::canonical(file, error);
        struct stat db{};
        if (error || ::stat(path.c_str(), &db) || !S_ISREG(db.st_mode) || db.st_nlink != 1)
            throw ProjectError{};
        directory = path.parent_path() / (".mapp-writer-" + std::to_string(db.st_ino));
        const bool created = ::mkdir(directory.c_str(), 0700) == 0;
        if (!created && errno != EEXIST)
            throw ProjectError{};
        descriptor = ::open(directory.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
        if (descriptor < 0)
            throw ProjectError{};
        if (::flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
            if (errno == EWOULDBLOCK)
                throw ProjectWriterBusy{};
            throw ProjectError{};
        }
        // The previous writer may have removed the directory between open and flock.
        if (!same_directory())
            throw ProjectError{};
        device = db.st_dev;
        inode = db.st_ino;
        remove_on_close = created;
    }

    bool owns(const std::filesystem::path& file) const {
        struct stat db{};
        return same_directory() && ::lstat(file.c_str(), &db) == 0 && S_ISREG(db.st_mode) &&
               db.st_nlink == 1 && db.st_dev == device && db.st_ino == inode;
    }

    bool remove(const std::filesystem::path& file) const {
        return owns(file) && ::unlink(file.c_str()) == 0;
    }

    ~WriterLease() {
        if (descriptor >= 0) {
            if (remove_on_close && same_directory())
                ::rmdir(directory.c_str());
            ::close(descriptor);
        }
    }

  private:
    bool same_directory() const noexcept {
        struct stat held{}, current{};
        return ::fstat(descriptor, &held) == 0 && ::lstat(directory.c_str(), &current) == 0 &&
               held.st_dev == current.st_dev && held.st_ino == current.st_ino;
    }
    int descriptor = -1;
    dev_t device{};
    ino_t inode{};
    std::filesystem::path directory;
    bool remove_on_close = false;
#endif
};
} // namespace mapp::detail
