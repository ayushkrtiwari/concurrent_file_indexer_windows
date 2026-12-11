#include "winindex/file_index.hpp"
#include "winindex/iocp_indexer.hpp"
#include "winindex/win32_handles.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK_TRUE(expr)                                                               \
    do {                                                                               \
        if (!(expr)) {                                                                 \
            std::cerr << "FAIL: " << #expr << " at line " << __LINE__ << "\n";         \
            ++g_failures;                                                              \
        }                                                                              \
    } while (false)

#define CHECK_EQ(lhs, rhs)                                                             \
    do {                                                                               \
        const auto& lval = (lhs);                                                      \
        const auto& rval = (rhs);                                                      \
        if (!(lval == rval)) {                                                         \
            std::cerr << "FAIL: " << #lhs << " == " << #rhs                            \
                      << " at line " << __LINE__ << "\n";                              \
            ++g_failures;                                                              \
        }                                                                              \
    } while (false)

struct TempTestTree {
    std::filesystem::path root;

    TempTestTree() {
        const auto base = std::filesystem::temp_directory_path();
        root = base / (L"winindex_test_" + std::to_wstring(::GetCurrentProcessId()));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }

    ~TempTestTree() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    void write_file(const std::filesystem::path& rel, std::size_t bytes) const {
        const auto full = root / rel;
        std::filesystem::create_directories(full.parent_path());
        std::ofstream ofs(full, std::ios::binary);
        std::string buf(bytes, 'x');
        ofs.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    }
};

void test_case_folding_and_extension() {
    CHECK_EQ(winindex::to_lower_copy(L"ReadMe.TXT"), std::wstring(L"readme.txt"));
    CHECK_EQ(winindex::extract_extension_lower(L"engine.cpp"), std::wstring(L"cpp"));
    CHECK_EQ(winindex::extract_extension_lower(L"makefile"), std::wstring(L""));
    CHECK_EQ(winindex::extract_extension_lower(L".gitignore"), std::wstring(L""));
    CHECK_EQ(winindex::extract_extension_lower(L"archive.tar.gz"), std::wstring(L"gz"));
}

void test_file_index_queries() {
    winindex::FileIndex idx;
    std::vector<winindex::DiscoveredFile> batch;

    auto make_file = [](const wchar_t* name, std::uint64_t size) {
        winindex::DiscoveredFile df;
        df.name = name;
        df.name_lower = winindex::to_lower_copy(df.name);
        df.ext_lower = winindex::extract_extension_lower(df.name_lower);
        df.size = size;
        return df;
    };

    batch.push_back(make_file(L"OrderBook.HPP", 1024));
    batch.push_back(make_file(L"OrderBook.cpp", 4096));
    batch.push_back(make_file(L"README.md", 512));
    idx.insert_directory_batch(L"C:\\Repo\\src", batch);

    CHECK_EQ(idx.file_count(), 3ULL);
    CHECK_EQ(idx.directory_count(), 1ULL);
    CHECK_EQ(idx.stats().total_bytes, 5632ULL);

    const auto by_name = idx.search_by_name(L"orderbook", 10);
    CHECK_EQ(by_name.size(), 2ULL);

    const auto by_ext_dot = idx.search_by_extension(L".hpp", 10);
    CHECK_EQ(by_ext_dot.size(), 1ULL);
    CHECK_EQ(by_ext_dot[0].full_path, std::wstring(L"C:\\Repo\\src\\OrderBook.HPP"));

    const auto by_ext_nodot = idx.search_by_extension(L"CPP", 10);
    CHECK_EQ(by_ext_nodot.size(), 1ULL);

    const auto exact = idx.find_exact_name(L"readme.md", 10);
    CHECK_EQ(exact.size(), 1ULL);

    const auto limited = idx.search_by_name(L"", 2);
    CHECK_EQ(limited.size(), 2ULL);

    idx.clear();
    CHECK_EQ(idx.file_count(), 0ULL);
    CHECK_EQ(idx.directory_count(), 0ULL);
}

void test_srwlock_concurrent_readers_and_writers() {
    winindex::FileIndex idx;
    std::atomic<bool> stop{false};

    constexpr int kWriters = 4;
    constexpr int kBatchesPerWriter = 250;
    constexpr int kFilesPerBatch = 10;

    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r) {
        readers.emplace_back([&]() {
            std::uint64_t prev_count = 0;
            while (!stop.load(std::memory_order_acquire)) {
                const auto st = idx.stats();
                CHECK_TRUE(st.total_files >= prev_count);
                prev_count = st.total_files;
                (void)idx.search_by_name(L"file_", 20);
                (void)idx.search_by_extension(L"dat", 20);
            }
        });
    }

    std::vector<std::thread> writers;
    for (int w = 0; w < kWriters; ++w) {
        writers.emplace_back([&, w]() {
            for (int b = 0; b < kBatchesPerWriter; ++b) {
                std::vector<winindex::DiscoveredFile> batch;
                batch.reserve(kFilesPerBatch);
                for (int f = 0; f < kFilesPerBatch; ++f) {
                    winindex::DiscoveredFile df;
                    df.name = L"file_" + std::to_wstring(w) + L"_" +
                              std::to_wstring(b) + L"_" + std::to_wstring(f) + L".dat";
                    df.name_lower = winindex::to_lower_copy(df.name);
                    df.ext_lower = L"dat";
                    df.size = 64;
                    batch.push_back(std::move(df));
                }
                const std::wstring dir =
                    L"C:\\Stress\\w" + std::to_wstring(w) + L"\\b" + std::to_wstring(b);
                idx.insert_directory_batch(dir, batch);
            }
        });
    }

    for (auto& t : writers) {
        t.join();
    }
    stop.store(true, std::memory_order_release);
    for (auto& t : readers) {
        t.join();
    }

    CHECK_EQ(idx.file_count(),
             static_cast<std::uint64_t>(kWriters * kBatchesPerWriter * kFilesPerBatch));
    CHECK_EQ(idx.directory_count(), static_cast<std::uint64_t>(kWriters * kBatchesPerWriter));
}

void test_iocp_indexer_parity_with_single_threaded() {
    TempTestTree tree;
    std::uint64_t expected_files = 0;
    std::uint64_t expected_bytes = 0;

    // Build nested multi-branch directory tree with empty leaf directories
    for (int d = 0; d < 12; ++d) {
        for (int sub = 0; sub < 5; ++sub) {
            for (int f = 0; f < 15; ++f) {
                const std::size_t sz = static_cast<std::size_t>((d + sub + f) * 17 + 1);
                const std::wstring ext = (f % 3 == 0) ? L".CPP" : ((f % 3 == 1) ? L".hpp" : L".txt");
                const std::filesystem::path rel =
                    std::filesystem::path(L"dir_" + std::to_wstring(d)) /
                    (L"sub_" + std::to_wstring(sub)) /
                    (L"item_" + std::to_wstring(f) + ext);
                tree.write_file(rel, sz);
                ++expected_files;
                expected_bytes += sz;
            }
        }
        std::filesystem::create_directories(tree.root / (L"empty_" + std::to_wstring(d)));
    }

    winindex::FileIndex single_idx;
    const auto single_sum = winindex::SingleThreadedIndexer::index_directory(
        tree.root.wstring(), single_idx);

    CHECK_EQ(single_sum.stats.total_files, expected_files);
    CHECK_EQ(single_sum.stats.total_bytes, expected_bytes);

    const auto single_all = single_idx.search_by_name(L"", expected_files + 100);
    std::set<std::wstring> single_paths;
    for (const auto& r : single_all) {
        single_paths.insert(r.full_path);
    }

    for (std::size_t threads : {1u, 2u, 4u, 8u, 16u}) {
        winindex::FileIndex iocp_idx;
        winindex::IocpIndexer indexer;
        winindex::IndexOptions opts;
        opts.num_threads = threads;

        const auto iocp_sum = indexer.index_directory(tree.root.wstring(), iocp_idx, opts);
        CHECK_EQ(iocp_sum.stats.total_files, expected_files);
        CHECK_EQ(iocp_sum.stats.total_bytes, expected_bytes);
        CHECK_EQ(iocp_sum.stats.total_directories, single_sum.stats.total_directories);

        const auto iocp_all = iocp_idx.search_by_name(L"", expected_files + 100);
        std::set<std::wstring> iocp_paths;
        for (const auto& r : iocp_all) {
            iocp_paths.insert(r.full_path);
        }
        CHECK_TRUE(iocp_paths == single_paths);

        const auto cpp_hits = iocp_idx.search_by_extension(L"cpp", 10000);
        CHECK_EQ(cpp_hits.size(), static_cast<std::size_t>(12 * 5 * 5));
    }
}

}  // namespace

int main() {
    test_case_folding_and_extension();
    test_file_index_queries();
    test_srwlock_concurrent_readers_and_writers();
    test_iocp_indexer_parity_with_single_threaded();

    if (g_failures == 0) {
        std::wcout << L"All ConcurrentFileIndexer tests passed!\n";
        return 0;
    }
    std::wcerr << g_failures << L" test assertion(s) failed.\n";
    return 1;
}
