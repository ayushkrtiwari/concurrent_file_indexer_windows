#include "winindex/iocp_indexer.hpp"

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <deque>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

#ifndef FIND_FIRST_EX_LARGE_FETCH
#define FIND_FIRST_EX_LARGE_FETCH 0x00000002
#endif

namespace winindex {

namespace {

[[nodiscard]] std::wstring normalize_root(std::wstring path) {
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    if (path.size() == 2 && path[1] == L':') {
        path.push_back(L'\\');
    }
    return path;
}

[[nodiscard]] std::wstring make_search_pattern(const std::wstring& dir) {
    std::wstring pattern;
    pattern.reserve(dir.size() + 2);
    pattern.append(dir);
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
        pattern.push_back(L'\\');
    }
    pattern.push_back(L'*');
    return pattern;
}

[[nodiscard]] std::wstring join_subdir(const std::wstring& dir, const wchar_t* name) {
    std::wstring sub;
    const std::size_t name_len = std::wcslen(name);
    sub.reserve(dir.size() + 1 + name_len);
    sub.append(dir);
    if (!sub.empty() && sub.back() != L'\\' && sub.back() != L'/') {
        sub.push_back(L'\\');
    }
    sub.append(name, name_len);
    return sub;
}

[[nodiscard]] bool is_dot_or_dotdot(const wchar_t* name) noexcept {
    return name[0] == L'.' &&
           (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'));
}

[[nodiscard]] std::size_t resolve_worker_count(std::size_t requested) noexcept {
    if (requested > 0) {
        return requested;
    }
    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    return std::clamp<std::size_t>(hw * 2, 4, 32);
}

[[nodiscard]] DiscoveredFile make_discovered_file(const WIN32_FIND_DATAW& ffd) {
    DiscoveredFile df;
    df.name = ffd.cFileName;
    df.name_lower = to_lower_copy(df.name);
    df.size = (static_cast<std::uint64_t>(ffd.nFileSizeHigh) << 32U) |
              static_cast<std::uint64_t>(ffd.nFileSizeLow);
    df.last_write_time = ffd.ftLastWriteTime;
    df.attributes = ffd.dwFileAttributes;
    return df;
}

}  // namespace

void IocpIndexer::enqueue_directory(RunContext* ctx, std::wstring path) {
    auto task = std::make_unique<DirTask>(DirTask{std::move(path)});
    ctx->pending_tasks.fetch_add(1, std::memory_order_acq_rel);

    if (!::PostQueuedCompletionStatus(ctx->iocp, 0, kKeyDirectoryTask,
                                      reinterpret_cast<LPOVERLAPPED>(task.get()))) {
        complete_task(ctx);
        return;
    }
    task.release();
}

void IocpIndexer::complete_task(RunContext* ctx) {
    if (ctx->pending_tasks.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        for (std::size_t i = 0; i < ctx->worker_count; ++i) {
            ::PostQueuedCompletionStatus(ctx->iocp, 0, kKeyShutdown, nullptr);
        }
    }
}

void IocpIndexer::process_directory(RunContext* ctx, const std::wstring& dir_path,
                                    std::vector<DiscoveredFile>& batch) {
    const std::wstring pattern = make_search_pattern(dir_path);

    WIN32_FIND_DATAW ffd{};
    UniqueFindHandle h_find(::FindFirstFileExW(
        pattern.c_str(),
        FindExInfoBasic,
        &ffd,
        FindExSearchNameMatch,
        nullptr,
        FIND_FIRST_EX_LARGE_FETCH));

    if (!h_find.valid()) {
        if (::GetLastError() == ERROR_ACCESS_DENIED) {
            ctx->access_denied_dirs.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }

    batch.clear();

    do {
        if (is_dot_or_dotdot(ffd.cFileName)) {
            continue;
        }

        const bool is_dir = (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const bool is_reparse = (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

        if (is_dir) {
            if (!is_reparse || ctx->options.follow_reparse_points) {
                enqueue_directory(ctx, join_subdir(dir_path, ffd.cFileName));
            }
            if (ctx->options.include_directories) {
                batch.push_back(make_discovered_file(ffd));
            }
        } else {
            batch.push_back(make_discovered_file(ffd));
        }
    } while (::FindNextFileW(h_find.get(), &ffd) != 0);

    h_find.reset();
    ctx->index->insert_directory_batch(dir_path, batch);
}

void IocpIndexer::worker_loop(RunContext* ctx) {
    std::vector<DiscoveredFile> batch;
    batch.reserve(128);

    for (;;) {
        DWORD bytes_transferred = 0;
        ULONG_PTR completion_key = 0;
        LPOVERLAPPED overlapped = nullptr;

        const BOOL ok = ::GetQueuedCompletionStatus(
            ctx->iocp, &bytes_transferred, &completion_key, &overlapped, INFINITE);

        if (!ok && overlapped == nullptr) {
            break;
        }

        if (completion_key == kKeyShutdown) {
            break;
        }

        if (completion_key == kKeyDirectoryTask && overlapped != nullptr) {
            std::unique_ptr<DirTask> task(reinterpret_cast<DirTask*>(overlapped));
            process_directory(ctx, task->path, batch);
            complete_task(ctx);
        }
    }
}

IndexRunSummary IocpIndexer::index_directory(const std::wstring& root_path,
                                             FileIndex& index,
                                             const IndexOptions& options) {
    const std::wstring normalized = normalize_root(root_path);
    const std::size_t workers = resolve_worker_count(options.num_threads);

    UniqueHandle iocp(::CreateIoCompletionPort(
        INVALID_HANDLE_VALUE, nullptr, 0, static_cast<DWORD>(workers)));
    if (!iocp.valid()) {
        throw std::runtime_error("CreateIoCompletionPort failed");
    }

    RunContext ctx;
    ctx.iocp = iocp.get();
    ctx.index = &index;
    ctx.options = options;
    ctx.worker_count = workers;

    const auto t0 = std::chrono::steady_clock::now();

    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (std::size_t i = 0; i < workers; ++i) {
        threads.emplace_back([&ctx]() { worker_loop(&ctx); });
    }

    enqueue_directory(&ctx, normalized);

    for (auto& t : threads) {
        if (t.joinable()) {
            t.join();
        }
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(t1 - t0).count();

    IndexRunSummary summary;
    summary.stats = index.stats();
    summary.elapsed_seconds = elapsed_sec;
    summary.threads_used = workers;
    summary.access_denied_dirs = ctx.access_denied_dirs.load(std::memory_order_relaxed);
    return summary;
}

IndexRunSummary SingleThreadedIndexer::index_directory(const std::wstring& root_path,
                                                       FileIndex& index,
                                                       const IndexOptions& options) {
    const std::wstring normalized = normalize_root(root_path);
    std::deque<std::wstring> queue;
    queue.push_back(normalized);

    std::uint64_t access_denied = 0;
    const auto t0 = std::chrono::steady_clock::now();

    std::vector<DiscoveredFile> batch;
    batch.reserve(64);

    while (!queue.empty()) {
        std::wstring dir_path = std::move(queue.front());
        queue.pop_front();

        const std::wstring pattern = make_search_pattern(dir_path);
        WIN32_FIND_DATAW ffd{};
        UniqueFindHandle h_find(::FindFirstFileExW(
            pattern.c_str(),
            FindExInfoBasic,
            &ffd,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH));

        if (!h_find.valid()) {
            if (::GetLastError() == ERROR_ACCESS_DENIED) {
                ++access_denied;
            }
            continue;
        }

        batch.clear();
        do {
            if (is_dot_or_dotdot(ffd.cFileName)) {
                continue;
            }
            const bool is_dir = (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const bool is_reparse = (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

            if (is_dir) {
                if (!is_reparse || options.follow_reparse_points) {
                    queue.push_back(join_subdir(dir_path, ffd.cFileName));
                }
                if (options.include_directories) {
                    batch.push_back(make_discovered_file(ffd));
                }
            } else {
                batch.push_back(make_discovered_file(ffd));
            }
        } while (::FindNextFileW(h_find.get(), &ffd) != 0);

        h_find.reset();
        index.insert_directory_batch(dir_path, batch);
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(t1 - t0).count();

    IndexRunSummary summary;
    summary.stats = index.stats();
    summary.elapsed_seconds = elapsed_sec;
    summary.threads_used = 1;
    summary.access_denied_dirs = access_denied;
    return summary;
}

}  // namespace winindex
