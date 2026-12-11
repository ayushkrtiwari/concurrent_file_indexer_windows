#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <utility>

namespace winindex {

/// RAII wrapper for standard Win32 HANDLE (closes via CloseHandle).
class UniqueHandle {
public:
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE handle) noexcept : handle_(handle) {}

    ~UniqueHandle() { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : handle_(other.release()) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] bool valid() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }
    explicit operator bool() const noexcept { return valid(); }

    HANDLE release() noexcept {
        HANDLE tmp = handle_;
        handle_ = nullptr;
        return tmp;
    }

    void reset(HANDLE new_handle = nullptr) noexcept {
        if (valid()) {
            ::CloseHandle(handle_);
        }
        handle_ = new_handle;
    }

private:
    HANDLE handle_{nullptr};
};

/// RAII wrapper for FindFirstFileExW search handles (closes via FindClose).
class UniqueFindHandle {
public:
    UniqueFindHandle() noexcept = default;
    explicit UniqueFindHandle(HANDLE handle) noexcept : handle_(handle) {}

    ~UniqueFindHandle() { reset(); }

    UniqueFindHandle(const UniqueFindHandle&) = delete;
    UniqueFindHandle& operator=(const UniqueFindHandle&) = delete;

    UniqueFindHandle(UniqueFindHandle&& other) noexcept : handle_(other.release()) {}
    UniqueFindHandle& operator=(UniqueFindHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] bool valid() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }
    explicit operator bool() const noexcept { return valid(); }

    HANDLE release() noexcept {
        HANDLE tmp = handle_;
        handle_ = INVALID_HANDLE_VALUE;
        return tmp;
    }

    void reset(HANDLE new_handle = INVALID_HANDLE_VALUE) noexcept {
        if (valid()) {
            ::FindClose(handle_);
        }
        handle_ = new_handle;
    }

private:
    HANDLE handle_{INVALID_HANDLE_VALUE};
};

/// Thin C++17 wrapper over Win32 SRWLOCK (Slim Reader/Writer Lock).
class SrwLock {
public:
    SrwLock() noexcept { ::InitializeSRWLock(&lock_); }

    SrwLock(const SrwLock&) = delete;
    SrwLock& operator=(const SrwLock&) = delete;

    void lock_exclusive() noexcept { ::AcquireSRWLockExclusive(&lock_); }
    void unlock_exclusive() noexcept { ::ReleaseSRWLockExclusive(&lock_); }

    void lock_shared() noexcept { ::AcquireSRWLockShared(&lock_); }
    void unlock_shared() noexcept { ::ReleaseSRWLockShared(&lock_); }

    [[nodiscard]] PSRWLOCK native_handle() noexcept { return &lock_; }

private:
    SRWLOCK lock_{};
};

/// RAII exclusive (writer) guard for SrwLock.
class ExclusiveSrwGuard {
public:
    explicit ExclusiveSrwGuard(SrwLock& lock) noexcept : lock_(lock) {
        lock_.lock_exclusive();
    }
    ~ExclusiveSrwGuard() { lock_.unlock_exclusive(); }

    ExclusiveSrwGuard(const ExclusiveSrwGuard&) = delete;
    ExclusiveSrwGuard& operator=(const ExclusiveSrwGuard&) = delete;

private:
    SrwLock& lock_;
};

/// RAII shared (reader) guard for SrwLock.
class SharedSrwGuard {
public:
    explicit SharedSrwGuard(SrwLock& lock) noexcept : lock_(lock) {
        lock_.lock_shared();
    }
    ~SharedSrwGuard() { lock_.unlock_shared(); }

    SharedSrwGuard(const SharedSrwGuard&) = delete;
    SharedSrwGuard& operator=(const SharedSrwGuard&) = delete;

private:
    SrwLock& lock_;
};

}  // namespace winindex
