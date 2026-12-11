# Concurrent File Indexer for Windows

A high-throughput Win32 C++17 file indexing and search tool powered by a thread pool built on **I/O Completion Ports (IOCP)** and a 64-shard **`SRWLOCK`**-protected concurrent index.

## Architecture

- **IOCP Thread Pool (`IocpIndexer`)**:
  - Uses `CreateIoCompletionPort`, `PostQueuedCompletionStatus`, and `GetQueuedCompletionStatus` to dynamically balance directory traversal across worker threads.
  - Enumerates directories via `FindFirstFileExW` with `FindExInfoBasic` and `FIND_FIRST_EX_LARGE_FETCH` to minimize kernel/metadata overhead.
  - Race-free completion protocol: `pending_tasks` is incremented *before* `PostQueuedCompletionStatus` and decremented only *after* child tasks are queued and directory batches are committed to `FileIndex`.
- **SRWLOCK-Protected Sharded Index (`FileIndex`)**:
  - 64 cache-line aligned (`alignas(64)`) shards, each guarded by a Win32 `SRWLOCK`.
  - Workers commit directory batches under brief exclusive shard locks (`AcquireSRWLockExclusive`).
  - Search queries (`search_by_name`, `search_by_extension`, `find_exact_name`) acquire shared locks (`AcquireSRWLockShared`) so concurrent readers run in parallel without blocking each other.
- **Single-Threaded Baseline (`SingleThreadedIndexer`)**:
  - Included for apples-to-apples `--bench` speedup measurements.

## Building & Running

### Visual Studio 2022 / MSBuild
1. Open `ConcurrentFileIndexer.sln` in Visual Studio 2022 and build `Release | x64`, or run from Developer PowerShell:
```powershell
msbuild ConcurrentFileIndexer.sln /p:Configuration=Release /p:Platform=x64
.\x64\Release\winindex_tests.exe
.\x64\Release\winindex.exe C:\ --bench
```

### CMake (MSVC or MinGW)
```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\winindex.exe C:\ --interactive
```

## CLI Examples

```powershell
# Index a drive/folder and compare IOCP vs single-threaded speed
winindex.exe C:\Users --bench

# Index and query by filename substring or extension
winindex.exe D:\Projects --query order_book --limit 25
winindex.exe D:\Projects --ext cpp --limit 50

# Interactive search session (supports live concurrent :reindex)
winindex.exe C:\ --interactive
```

## Concurrency & WinDbg Verification Notes

- Run under **WinDbg** (`~* k`, `!locks`, `!handle`) or Visual Studio Parallel Stacks to inspect IOCP worker frames (`GetQueuedCompletionStatus`) and `SRWLOCK` ownership during stress runs.
- `tests/test_indexer.cpp` runs multi-threaded `SRWLOCK` reader/writer stress tests and compares `IocpIndexer` across 1, 2, 4, 8, and 16 worker threads against `SingleThreadedIndexer`.

## Development & Contribution

Use CMake 3.21+ and Ninja. Run both development and production-release checks with:

```powershell
pwsh -File scripts/check.ps1
```

The script uses `dev` (Debug) and `release` (Release) CMake presets. See [CONTRIBUTING.md](CONTRIBUTING.md) for workflow, coding, testing, and pull-request expectations. Security reports follow [SECURITY.md](SECURITY.md).

Until remote CI is re-enabled, the local check is the source of truth for validation.
