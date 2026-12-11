#include "winindex/file_index.hpp"
#include "winindex/iocp_indexer.hpp"

#include <shellapi.h>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void print_usage() {
    std::wcout
        << L"Concurrent File Indexer for Windows (IOCP + SRWLOCK)\n\n"
        << L"Usage:\n"
        << L"  winindex <root_path> [options]\n\n"
        << L"Options:\n"
        << L"  --threads <N>       Number of IOCP worker threads (default: auto)\n"
        << L"  --query <text>      Search indexed filenames (case-insensitive substring)\n"
        << L"  --ext <ext>         Filter indexed files by extension (e.g. cpp or .cpp)\n"
        << L"  --exact <name>      Exact filename search (case-insensitive)\n"
        << L"  --limit <N>         Maximum results to print (default: 50)\n"
        << L"  --bench             Compare IOCP thread pool vs single-threaded baseline\n"
        << L"  --interactive       Enter interactive search prompt after indexing\n"
        << L"  --follow-links      Traverse NTFS reparse points / junctions\n"
        << L"  --help              Show this help message\n";
}

void print_summary(const wchar_t* label, const winindex::IndexRunSummary& s) {
    const double rate = (s.elapsed_seconds > 0.0)
                            ? static_cast<double>(s.stats.total_files) / s.elapsed_seconds
                            : 0.0;
    const double mb = static_cast<double>(s.stats.total_bytes) / (1024.0 * 1024.0);

    std::wcout << L"[" << label << L"]\n"
               << L"  Threads:     " << s.threads_used << L"\n"
               << L"  Files:       " << s.stats.total_files << L"\n"
               << L"  Directories: " << s.stats.total_directories << L"\n"
               << L"  Total Size:  " << std::fixed << std::setprecision(2) << mb << L" MiB\n"
               << L"  Elapsed:     " << std::setprecision(3) << s.elapsed_seconds << L" s\n"
               << L"  Throughput:  " << std::setprecision(0) << rate << L" files/sec\n";
    if (s.access_denied_dirs > 0) {
        std::wcout << L"  Skipped (Access Denied): " << s.access_denied_dirs << L"\n";
    }
}

void print_results(const std::vector<winindex::SearchResult>& results, double query_ms) {
    std::wcout << L"Found " << results.size() << L" match(es) in "
               << std::fixed << std::setprecision(3) << query_ms << L" ms:\n";
    for (const auto& r : results) {
        std::wcout << L"  " << std::setw(12) << r.size << L" B  " << r.full_path << L"\n";
    }
}

void run_interactive(winindex::FileIndex& index,
                     const std::wstring& root_path,
                     const winindex::IndexOptions& opts,
                     std::size_t limit) {
    std::wcout << L"\nInteractive search ready. Commands:\n"
               << L"  <text>        Substring search\n"
               << L"  :ext <ext>    Extension search\n"
               << L"  :exact <name> Exact filename search\n"
               << L"  :stats        Print current index statistics\n"
               << L"  :reindex      Rebuild index asynchronously while queries remain active\n"
               << L"  :quit         Exit\n";

    std::wstring line;
    std::thread bg_reindex;

    while (true) {
        std::wcout << L"\n> ";
        if (!std::getline(std::wcin, line)) {
            break;
        }
        if (line.empty()) {
            continue;
        }
        if (line == L":quit" || line == L":exit") {
            break;
        }
        if (line == L":stats") {
            const auto st = index.stats();
            std::wcout << L"Files: " << st.total_files
                       << L" | Directories: " << st.total_directories
                       << L" | Bytes: " << st.total_bytes << L"\n";
            continue;
        }
        if (line == L":reindex") {
            if (bg_reindex.joinable()) {
                bg_reindex.join();
            }
            std::wcout << L"Starting background IOCP re-index (concurrent SRWLOCK queries enabled)...\n";
            bg_reindex = std::thread([&index, &root_path, opts]() {
                winindex::IocpIndexer indexer;
                index.clear();
                (void)indexer.index_directory(root_path, index, opts);
            });
            continue;
        }

        const auto q0 = std::chrono::steady_clock::now();
        std::vector<winindex::SearchResult> results;
        if (line.rfind(L":ext ", 0) == 0) {
            results = index.search_by_extension(std::wstring_view(line).substr(5), limit);
        } else if (line.rfind(L":exact ", 0) == 0) {
            results = index.find_exact_name(std::wstring_view(line).substr(7), limit);
        } else {
            results = index.search_by_name(line, limit);
        }
        const auto q1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(q1 - q0).count();
        print_results(results, ms);
    }

    if (bg_reindex.joinable()) {
        bg_reindex.join();
    }
}

}  // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    if (argv == nullptr) {
        std::wcerr << L"Failed to parse command line.\n";
        return 1;
    }

    struct ArgvGuard {
        LPWSTR* ptr;
        ~ArgvGuard() { ::LocalFree(ptr); }
    } argv_guard{argv};

    if (argc < 2) {
        print_usage();
        return 1;
    }

    std::wstring root_path;
    winindex::IndexOptions options;
    std::wstring query;
    std::wstring ext;
    std::wstring exact;
    std::size_t limit = 50;
    bool run_bench = false;
    bool interactive = false;

    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--help" || arg == L"-h") {
            print_usage();
            return 0;
        } else if (arg == L"--threads" && i + 1 < argc) {
            options.num_threads = static_cast<std::size_t>(std::wcstoull(argv[++i], nullptr, 10));
        } else if (arg == L"--query" && i + 1 < argc) {
            query = argv[++i];
        } else if (arg == L"--ext" && i + 1 < argc) {
            ext = argv[++i];
        } else if (arg == L"--exact" && i + 1 < argc) {
            exact = argv[++i];
        } else if (arg == L"--limit" && i + 1 < argc) {
            limit = static_cast<std::size_t>(std::wcstoull(argv[++i], nullptr, 10));
        } else if (arg == L"--bench") {
            run_bench = true;
        } else if (arg == L"--interactive") {
            interactive = true;
        } else if (arg == L"--follow-links") {
            options.follow_reparse_points = true;
        } else if (root_path.empty() && arg[0] != L'-') {
            root_path = std::wstring(arg);
        } else {
            std::wcerr << L"Unknown or incomplete argument: " << arg << L"\n";
            return 1;
        }
    }

    if (root_path.empty()) {
        print_usage();
        return 1;
    }

    const DWORD attrs = ::GetFileAttributesW(root_path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        std::wcerr << L"Error: Root path is not an accessible directory: " << root_path << L"\n";
        return 1;
    }

    if (run_bench) {
        winindex::FileIndex single_index;
        const auto single_sum = winindex::SingleThreadedIndexer::index_directory(
            root_path, single_index, options);
        print_summary(L"Single-Threaded Baseline", single_sum);

        winindex::FileIndex iocp_index;
        winindex::IocpIndexer iocp_indexer;
        const auto iocp_sum = iocp_indexer.index_directory(root_path, iocp_index, options);
        std::wcout << L"\n";
        print_summary(L"IOCP Thread Pool", iocp_sum);

        const double speedup = (iocp_sum.elapsed_seconds > 0.0)
                                   ? (single_sum.elapsed_seconds / iocp_sum.elapsed_seconds)
                                   : 1.0;
        std::wcout << L"\nSpeedup: " << std::fixed << std::setprecision(2) << speedup << L"x\n";
        return 0;
    }

    winindex::FileIndex index;
    winindex::IocpIndexer indexer;
    const auto summary = indexer.index_directory(root_path, index, options);
    print_summary(L"IOCP Indexer", summary);

    if (!query.empty()) {
        const auto q0 = std::chrono::steady_clock::now();
        const auto results = index.search_by_name(query, limit);
        const auto q1 = std::chrono::steady_clock::now();
        print_results(results, std::chrono::duration<double, std::milli>(q1 - q0).count());
    }
    if (!ext.empty()) {
        const auto q0 = std::chrono::steady_clock::now();
        const auto results = index.search_by_extension(ext, limit);
        const auto q1 = std::chrono::steady_clock::now();
        print_results(results, std::chrono::duration<double, std::milli>(q1 - q0).count());
    }
    if (!exact.empty()) {
        const auto q0 = std::chrono::steady_clock::now();
        const auto results = index.find_exact_name(exact, limit);
        const auto q1 = std::chrono::steady_clock::now();
        print_results(results, std::chrono::duration<double, std::milli>(q1 - q0).count());
    }

    if (interactive) {
        run_interactive(index, root_path, options, limit);
    }

    return 0;
}
