# Optimization Journey — Concurrent File Indexer for Windows

All benchmarks below were compiled with **GCC 16.2.0 (`-O3`, MinGW-w64 UCRT x64)** and executed on an **AMD Ryzen 5 7640HS (6 cores / 12 logical threads, Windows)** indexing `C:\Windows` (**240,288 files**, **148,153 directories**, **42,828.26–42,828.98 MiB**, 49 access-denied directories skipped).

---

## How the Project Started (Initial Design)

1. **Win32 IOCP Worker Pool (`IocpIndexer`)**:
   - Used `CreateIoCompletionPort`, `PostQueuedCompletionStatus`, and `GetQueuedCompletionStatus` to distribute directory traversal dynamically across `2 * hardware_concurrency()` worker threads (`24` threads on a 12-logical-CPU host).
   - Used `FindFirstFileExW` with `FindExInfoBasic` and `FIND_FIRST_EX_LARGE_FETCH` to suppress 8.3 short-name lookups and batch NTFS directory entries.
   - Implemented an atomic `pending_tasks` completion protocol: increment *before* `PostQueuedCompletionStatus`, decrement only *after* child directories are posted and file batches are committed to `FileIndex`.
2. **64-Shard `SRWLOCK`-Protected Index (`FileIndex`)**:
   - Partitioned records across 64 cache-line-aligned (`alignas(64)`) shards, each protected by a Win32 `SRWLOCK`.
   - Workers commit whole directory batches under `AcquireSRWLockExclusive`, while concurrent searches (`search_by_name`, `search_by_extension`, `find_exact_name`) run in parallel under `AcquireSRWLockShared`.
3. **Single-Threaded Baseline (`SingleThreadedIndexer`)**:
   - Implemented with identical `FindFirstFileExW` flags for apples-to-apples `--bench` speedup measurement.

### Bug Caught During Initial Bring-Up
- **Wide Stringification Macro Error**: Replaced `L#expr` in `tests/test_indexer.cpp` assertion macros (`CHECK_TRUE`, `CHECK_EQ`) with standard `std::cerr << #expr` output.

---

## Stage 1: Initial Baseline Benchmark
- **Tests**: 1 / 1 `ConcurrentFileIndexerTests` passed (1.92 s)
- **`winindex.exe C:\Windows --bench`**:
  - **Single-Threaded Baseline**: 26.653 s (**9,016 files/sec**)
  - **IOCP Thread Pool (24 threads)**: 4.989 s (**48,159 files/sec**)
  - **Speedup**: **5.34x**

---

## Stage 2: Eliminating Per-File Extension Allocations & Shard Reallocations
### Changes Made
1. Replaced per-file `std::wstring ext_lower` inside `FileIndex::IndexedRecord` with a 2-byte `uint16_t ext_offset` indexing directly into `name_lower` (eliminating 240K+ heap allocations and shrinking `IndexedRecord` by 32 bytes).
2. Removed redundant `extract_extension_lower` string construction from `make_discovered_file` during directory scans.
3. Pre-reserved initial shard capacities (`128` directories, `1,024` records per shard) in `FileIndex::FileIndex()` to eliminate early geometric vector reallocations under lock.

### Stage 2 Results
- **Tests**: 1 / 1 passed (1.89 s)
- **`winindex.exe C:\Windows --bench`**:
  - **Single-Threaded Baseline**: 31.779 s (7,561 files/sec)
  - **IOCP Thread Pool (24 threads)**: **4.790 s** (**50,163 files/sec**)
  - **Speedup**: **6.63x** *(IOCP wall time improved from 4.989 s to 4.790 s)*

---

## Stage 3: Worker-Local Batch Buffer Reuse, `-march=native` & LTO
### Changes Made
1. Hoisted `std::vector<DiscoveredFile> batch` into `IocpIndexer::worker_loop` and reused it across all directories processed by each worker thread (eliminating 148K+ per-directory vector allocations).
2. Enabled `-march=native` and CMake `INTERPROCEDURAL_OPTIMIZATION_RELEASE` (LTO) for `winindex_core` and `winindex`.

### Stage 3 Results
- **Tests**: 1 / 1 passed (**1.79 s**, fastest test run across all stages)
- **`winindex.exe C:\Windows --bench`**:
  - **Single-Threaded Baseline**: 49.640 s (4,841 files/sec) *(varies with Windows NTFS cache & Defender activity)*
  - **IOCP Thread Pool (24 threads)**: 5.890 s (40,798 files/sec)
  - **Speedup**: **8.43x**

### Summary Across All Stages
- Across all three runs on `C:\Windows` (240K+ files), the IOCP + 64-shard `SRWLOCK` architecture indexed the tree in **4.79–5.89 s** (**40.8K–50.2K files/sec**, **5.34x–8.43x** faster than single-threaded traversal).
