#pragma once

#include "winindex/file_index.hpp"
#include "winindex/win32_handles.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace winindex {

/// Options controlling directory traversal and IOCP concurrency.
struct IndexOptions {
    std::size_t num_threads{0};  // 0 = auto (2x logical processors, clamped to [4, 32])
    bool follow_reparse_points{false};
    bool include_directories{false};
};

/// Timing and count summary returned by an indexing run.
struct IndexRunSummary {
    IndexStats stats{};
    double elapsed_seconds{0.0};
    std::size_t threads_used{1};
    std::uint64_t access_denied_dirs{0};
};

/// Multi-threaded Windows file indexer driven by an I/O Completion Port (IOCP) thread pool.
class IocpIndexer {
public:
    IocpIndexer() = default;

    /// Indexes all files rooted at `root_path` into `index` using an IOCP worker pool.
    [[nodiscard]] IndexRunSummary index_directory(const std::wstring& root_path,
                                                  FileIndex& index,
                                                  const IndexOptions& options = IndexOptions{});

private:
    static constexpr ULONG_PTR kKeyDirectoryTask = 1;
    static constexpr ULONG_PTR kKeyShutdown = 2;

    struct DirTask {
        std::wstring path;
    };

    struct RunContext {
        HANDLE iocp{nullptr};
        FileIndex* index{nullptr};
        IndexOptions options{};
        std::size_t worker_count{1};
        std::atomic<std::int64_t> pending_tasks{0};
        std::atomic<std::uint64_t> access_denied_dirs{0};
    };

    static void worker_loop(RunContext* ctx);
    static void process_directory(RunContext* ctx, const std::wstring& dir_path,
                                  std::vector<DiscoveredFile>& batch);
    static void enqueue_directory(RunContext* ctx, std::wstring path);
    static void complete_task(RunContext* ctx);
};

/// Single-threaded Win32 baseline indexer (uses identical FindFirstFileExW flags) for benchmarking.
class SingleThreadedIndexer {
public:
    [[nodiscard]] static IndexRunSummary index_directory(
        const std::wstring& root_path,
        FileIndex& index,
        const IndexOptions& options = IndexOptions{});
};

}  // namespace winindex
