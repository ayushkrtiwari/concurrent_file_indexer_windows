#include "winindex/file_index.hpp"

#include <cwctype>
#include <utility>

namespace winindex {

std::wstring to_lower_copy(std::wstring_view text) {
    std::wstring out;
    out.resize(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (ch >= L'A' && ch <= L'Z') {
            out[i] = static_cast<wchar_t>(ch + (L'a' - L'A'));
        } else if (ch < 128) {
            out[i] = ch;
        } else {
            out[i] = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch)));
        }
    }
    return out;
}

std::wstring extract_extension_lower(std::wstring_view filename_lower) {
    const std::size_t dot = filename_lower.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot == 0 || dot + 1 >= filename_lower.size()) {
        return std::wstring{};
    }
    return std::wstring(filename_lower.substr(dot + 1));
}

namespace {

[[nodiscard]] std::uint16_t find_extension_offset(std::wstring_view filename_lower) noexcept {
    const std::size_t dot = filename_lower.find_last_of(L'.');
    if (dot == std::wstring_view::npos || dot == 0 || dot + 1 >= filename_lower.size() ||
        dot + 1 >= FileIndex::kNoExtension) {
        return FileIndex::kNoExtension;
    }
    return static_cast<std::uint16_t>(dot + 1);
}

}  // namespace

FileIndex::FileIndex() {
    for (auto& shard : shards_) {
        shard.directories.reserve(128);
        shard.records.reserve(1024);
    }
}

std::size_t FileIndex::shard_for_directory(std::wstring_view dir_path) noexcept {
    // FNV-1a 64-bit hash over UTF-16 code units
    std::uint64_t hash = 14695981039346656037ULL;
    for (wchar_t ch : dir_path) {
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ULL;
    }
    return static_cast<std::size_t>(hash & (kNumShards - 1));
}

std::wstring FileIndex::join_path(std::wstring_view dir, std::wstring_view file) {
    std::wstring full;
    full.reserve(dir.size() + 1 + file.size());
    full.append(dir);
    if (!full.empty() && full.back() != L'\\' && full.back() != L'/') {
        full.push_back(L'\\');
    }
    full.append(file);
    return full;
}

void FileIndex::clear() {
    for (auto& shard : shards_) {
        ExclusiveSrwGuard guard(shard.lock);
        shard.directories.clear();
        shard.records.clear();
    }
    total_files_.store(0, std::memory_order_release);
    total_directories_.store(0, std::memory_order_release);
    total_bytes_.store(0, std::memory_order_release);
}

void FileIndex::insert_directory_batch(const std::wstring& dir_path,
                                       std::vector<DiscoveredFile>& files) {
    const std::size_t shard_idx = shard_for_directory(dir_path);
    Shard& shard = shards_[shard_idx];

    std::uint64_t batch_bytes = 0;
    const std::uint64_t batch_files = static_cast<std::uint64_t>(files.size());

    {
        ExclusiveSrwGuard guard(shard.lock);
        const std::uint32_t dir_id = static_cast<std::uint32_t>(shard.directories.size());
        shard.directories.push_back(dir_path);

        if (!files.empty()) {
            shard.records.reserve(shard.records.size() + files.size());
            for (auto& f : files) {
                batch_bytes += f.size;
                const std::uint16_t ext_off = find_extension_offset(f.name_lower);
                shard.records.push_back(IndexedRecord{
                    dir_id,
                    ext_off,
                    std::move(f.name),
                    std::move(f.name_lower),
                    f.size,
                    f.last_write_time,
                    f.attributes
                });
            }
        }
    }

    total_directories_.fetch_add(1, std::memory_order_relaxed);
    if (batch_files > 0) {
        total_files_.fetch_add(batch_files, std::memory_order_relaxed);
        total_bytes_.fetch_add(batch_bytes, std::memory_order_relaxed);
    }
}

std::vector<SearchResult> FileIndex::search_by_name(std::wstring_view query,
                                                    std::size_t max_results) const {
    std::vector<SearchResult> results;
    if (max_results == 0) {
        return results;
    }

    const std::wstring q_lower = to_lower_copy(query);
    results.reserve(max_results < 256 ? max_results : 256);

    for (const auto& shard : shards_) {
        SharedSrwGuard guard(shard.lock);
        for (const auto& rec : shard.records) {
            if (q_lower.empty() || rec.name_lower.find(q_lower) != std::wstring::npos) {
                results.push_back(SearchResult{
                    join_path(shard.directories[rec.dir_idx], rec.name),
                    rec.name,
                    rec.size,
                    rec.last_write_time,
                    rec.attributes
                });
                if (results.size() >= max_results) {
                    return results;
                }
            }
        }
    }
    return results;
}

std::vector<SearchResult> FileIndex::search_by_extension(std::wstring_view ext,
                                                         std::size_t max_results) const {
    std::vector<SearchResult> results;
    if (max_results == 0) {
        return results;
    }

    if (!ext.empty() && ext.front() == L'.') {
        ext.remove_prefix(1);
    }
    const std::wstring ext_lower = to_lower_copy(ext);
    results.reserve(max_results < 256 ? max_results : 256);

    for (const auto& shard : shards_) {
        SharedSrwGuard guard(shard.lock);
        for (const auto& rec : shard.records) {
            if (rec.ext_offset != kNoExtension &&
                std::wstring_view(rec.name_lower).substr(rec.ext_offset) == ext_lower) {
                results.push_back(SearchResult{
                    join_path(shard.directories[rec.dir_idx], rec.name),
                    rec.name,
                    rec.size,
                    rec.last_write_time,
                    rec.attributes
                });
                if (results.size() >= max_results) {
                    return results;
                }
            }
        }
    }
    return results;
}

std::vector<SearchResult> FileIndex::find_exact_name(std::wstring_view filename,
                                                     std::size_t max_results) const {
    std::vector<SearchResult> results;
    if (max_results == 0) {
        return results;
    }

    const std::wstring target_lower = to_lower_copy(filename);
    for (const auto& shard : shards_) {
        SharedSrwGuard guard(shard.lock);
        for (const auto& rec : shard.records) {
            if (rec.name_lower == target_lower) {
                results.push_back(SearchResult{
                    join_path(shard.directories[rec.dir_idx], rec.name),
                    rec.name,
                    rec.size,
                    rec.last_write_time,
                    rec.attributes
                });
                if (results.size() >= max_results) {
                    return results;
                }
            }
        }
    }
    return results;
}

IndexStats FileIndex::stats() const noexcept {
    return IndexStats{
        total_files_.load(std::memory_order_acquire),
        total_directories_.load(std::memory_order_acquire),
        total_bytes_.load(std::memory_order_acquire)
    };
}

std::uint64_t FileIndex::file_count() const noexcept {
    return total_files_.load(std::memory_order_acquire);
}

std::uint64_t FileIndex::directory_count() const noexcept {
    return total_directories_.load(std::memory_order_acquire);
}

}  // namespace winindex
