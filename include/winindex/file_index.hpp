#pragma once

#include "winindex/win32_handles.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace winindex {

/// Raw file metadata discovered during Win32 directory enumeration.
struct DiscoveredFile {
    std::wstring name;
    std::wstring name_lower;
    std::wstring ext_lower;
    std::uint64_t size{0};
    FILETIME last_write_time{};
    DWORD attributes{0};
};

/// Search result returned to callers.
struct SearchResult {
    std::wstring full_path;
    std::wstring name;
    std::uint64_t size{0};
    FILETIME last_write_time{};
    DWORD attributes{0};
};

/// Aggregate index statistics.
struct IndexStats {
    std::uint64_t total_files{0};
    std::uint64_t total_directories{0};
    std::uint64_t total_bytes{0};
};

/// Fast case-folding helper (ASCII fast path with std::towlower fallback).
[[nodiscard]] std::wstring to_lower_copy(std::wstring_view text);

/// Extracts lowercased extension without the leading dot (e.g., L"cpp").
[[nodiscard]] std::wstring extract_extension_lower(std::wstring_view filename_lower);

/// Sharded, SRWLOCK-protected concurrent file index.
/// Writers acquire exclusive shard locks in directory batches; readers acquire shared locks.
class FileIndex {
public:
    static constexpr std::size_t kNumShards = 64;
    static constexpr std::uint16_t kNoExtension = 0xFFFFu;

    FileIndex();

    FileIndex(const FileIndex&) = delete;
    FileIndex& operator=(const FileIndex&) = delete;

    /// Clears all indexed records across all shards.
    void clear();

    /// Inserts a batch of files belonging to `dir_path` under the target shard's exclusive SRWLOCK.
    /// Moves file strings from `files` to minimize allocations inside the lock.
    void insert_directory_batch(const std::wstring& dir_path, std::vector<DiscoveredFile>& files);

    /// Case-insensitive substring search over file names across all shards (shared SRWLOCK).
    [[nodiscard]] std::vector<SearchResult> search_by_name(
        std::wstring_view query, std::size_t max_results = 100) const;

    /// Case-insensitive extension search (accepts "cpp" or ".cpp") using shared SRWLOCK.
    [[nodiscard]] std::vector<SearchResult> search_by_extension(
        std::wstring_view ext, std::size_t max_results = 100) const;

    /// Case-insensitive exact filename lookup using shared SRWLOCK.
    [[nodiscard]] std::vector<SearchResult> find_exact_name(
        std::wstring_view filename, std::size_t max_results = 100) const;

    [[nodiscard]] IndexStats stats() const noexcept;
    [[nodiscard]] std::uint64_t file_count() const noexcept;
    [[nodiscard]] std::uint64_t directory_count() const noexcept;

private:
    struct IndexedRecord {
        std::uint32_t dir_idx{0};
        std::uint16_t ext_offset{kNoExtension};
        std::wstring name;
        std::wstring name_lower;
        std::uint64_t size{0};
        FILETIME last_write_time{};
        DWORD attributes{0};
    };

    struct alignas(64) Shard {
        mutable SrwLock lock;
        std::vector<std::wstring> directories;
        std::vector<IndexedRecord> records;
    };

    [[nodiscard]] static std::size_t shard_for_directory(std::wstring_view dir_path) noexcept;
    [[nodiscard]] static std::wstring join_path(std::wstring_view dir, std::wstring_view file);

    std::array<Shard, kNumShards> shards_;
    std::atomic<std::uint64_t> total_files_{0};
    std::atomic<std::uint64_t> total_directories_{0};
    std::atomic<std::uint64_t> total_bytes_{0};
};

}  // namespace winindex
