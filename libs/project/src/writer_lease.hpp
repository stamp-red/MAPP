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

    ~WriterLease() {
        if (locked)
            UnlockFileEx(handle, 0, 1, 0, &region);
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }

  private:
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
        remove_on_close = created;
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
    std::filesystem::path directory;
    bool remove_on_close = false;
#endif
};
} // namespace mapp::detail
