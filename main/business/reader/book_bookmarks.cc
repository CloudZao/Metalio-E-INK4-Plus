#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <utility>
#include <esp_log.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif
#include "assets/lang_config.h"
#include "book_bookmarks.h"
#include "infra/storage/sd_data_layout.h"

using BookBookmarksBytes = std::vector<uint8_t>;

static void Put32(BookBookmarksBytes& bytes, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        bytes.push_back(value >> (i * 8));
    }
}

static void Put64(BookBookmarksBytes& bytes, uint64_t value) {
    Put32(bytes, value);
    Put32(bytes, value >> 32);
}

static uint32_t Checksum(const BookBookmarksBytes& bytes, size_t length) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

struct BookBookmarksCursor {
    const BookBookmarksBytes& bytes;
    size_t pos = 4;
    bool ok = true;

    uint32_t U32() {
        if (pos + 4 > bytes.size()) {
            ok = false;
            return 0;
        }
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= uint32_t(bytes[pos++]) << (i * 8);
        }
        return value;
    }

    uint64_t U64() {
        uint64_t low = U32();
        return low | (uint64_t(U32()) << 32);
    }

    BookSourcePosition Position() {
        BookSourcePosition p;
        p.chapter = U32();
        p.block = U32();
        p.offset = U32();
        return p;
    }
};

static bool Read(const std::string& path, uint64_t size, int64_t mtime, uint32_t format,
                 std::vector<BookBookmark>& entries, std::string& error, bool& missing) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        missing = errno == ENOENT;
        error = LangString_BOOK_BOOKMARK_CANNOT_READ_BOOKMARKS;
        return false;
    }
    missing = false;
    std::fseek(file, 0, SEEK_END);
    const long length = std::ftell(file);
    std::rewind(file);
    if (length < 36 ||
        length > long(36 + BookBookmarkStore::kMaxBookmarks * (44 + BookBookmarkStore::kMaxExcerptBytes))) {
        std::fclose(file);
        error = LangString_BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED;
        return false;
    }
    BookBookmarksBytes bytes;
    try {
        bytes.resize(length);
    } catch (...) {
        std::fclose(file);
        throw;
    }
    const bool read_ok = std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size();
    std::fclose(file);
    if (!read_ok || std::memcmp(bytes.data(), "BKM1", 4)) {
        error = LangString_BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED;
        return false;
    }
    BookBookmarksCursor crc{bytes};
    crc.pos = bytes.size() - 4;
    if (crc.U32() != Checksum(bytes, bytes.size() - 4)) {
        error = LangString_BOOK_BOOKMARK_BOOKMARK_VERIFICATION_FAILED;
        return false;
    }
    BookBookmarksCursor cursor{bytes};
    const uint32_t version = cursor.U32();
    const uint64_t saved_size = cursor.U64();
    const int64_t saved_mtime = static_cast<int64_t>(cursor.U64());
    const uint32_t saved_format = cursor.U32();
    const uint32_t count = cursor.U32();
    if (version != 1 || count > BookBookmarkStore::kMaxBookmarks) {
        error = LangString_BOOK_BOOKMARK_UNSUPPORTED_BOOKMARK_FILE;
        return false;
    }
    if (saved_size != size || saved_format != format || (saved_mtime && mtime && saved_mtime != mtime)) {
        error =
            LangString_BOOK_BOOKMARK_THE_BOOK_HAS_CHANGED_ORIGINAL_BOOKMARKS_CANNOT_BE_LOCATED;
        return false;
    }
    std::vector<BookBookmark> loaded;
    loaded.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        BookBookmark entry;
        entry.id = cursor.U32();
        entry.start = cursor.Position();
        entry.end = cursor.Position();
        entry.page = cursor.U32();
        entry.added_at = static_cast<int64_t>(cursor.U64());
        const uint32_t len = cursor.U32();
        if (!cursor.ok || !entry.id || len > BookBookmarkStore::kMaxExcerptBytes ||
            cursor.pos + len > bytes.size() - 4 || !SourceBefore(entry.start, entry.end) ||
            std::any_of(loaded.begin(), loaded.end(),
                        [&](const BookBookmark& other) { return other.id == entry.id; })) {
            error = LangString_BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED;
            return false;
        }
        entry.excerpt.assign(reinterpret_cast<const char*>(bytes.data() + cursor.pos), len);
        cursor.pos += len;
        loaded.push_back(std::move(entry));
    }
    if (!cursor.ok || cursor.pos != bytes.size() - 4) {
        error = LangString_BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED;
        return false;
    }
    std::sort(loaded.begin(), loaded.end(), [](const BookBookmark& a, const BookBookmark& b) { return a.id > b.id; });
    entries.swap(loaded);
    return true;
}

void BookBookmarkStore::Load(const std::string& book_path, uint64_t size, int64_t mtime, uint32_t format,
                             bool matched_fingerprint) {
    path_ = SdDataBookPath(book_path.c_str(), ".bmk");
    file_size_ = size;
    mtime_ = mtime;
    format_ = format;
    entries_.clear();
    error_.clear();
    try {
        bool missing = false;
        const auto expected_mtime = matched_fingerprint ? 0 : mtime;
        if (Read(path_, size, expected_mtime, format, entries_, error_, missing)) {
            error_.clear();
            return;
        }
        std::string read_error = missing ? std::string{} : error_;
        for (const auto* suffix : {".tmp", ".backup", ".previous"}) {
            bool absent = false;
            const auto backup = path_ + suffix;
            if (Read(backup, size, expected_mtime, format, entries_, error_, absent)) {
                if (missing && std::rename(backup.c_str(), path_.c_str()) != 0) {
                    ESP_LOGW("BookBookmarks", "operation=restore stage=promote errno=%d", errno);
                }
                error_.clear();
                return;
            }
            if (!absent && read_error.empty()) {
                read_error = error_;
            }
        }
        error_ = std::move(read_error);
    } catch (const std::bad_alloc&) {
        entries_.clear();
        error_ = LangString_BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_READ_BOOKMARKS;
    }
}

bool BookBookmarkStore::Save(const std::vector<BookBookmark>& entries, std::string& error) {
    if (!error_.empty()) {
        error = error_;
        return false;
    }
    BookBookmarksBytes bytes{'B', 'K', 'M', '1'};
    Put32(bytes, 1);
    Put64(bytes, file_size_);
    Put64(bytes, mtime_);
    Put32(bytes, format_);
    Put32(bytes, entries.size());
    for (const auto& entry : entries) {
        Put32(bytes, entry.id);
        for (const auto& p : {entry.start, entry.end}) {
            Put32(bytes, p.chapter);
            Put32(bytes, p.block);
            Put32(bytes, p.offset);
        }
        Put32(bytes, entry.page);
        Put64(bytes, entry.added_at);
        Put32(bytes, entry.excerpt.size());
        bytes.insert(bytes.end(), entry.excerpt.begin(), entry.excerpt.end());
    }
    Put32(bytes, Checksum(bytes, bytes.size()));
    const std::string temporary = path_ + ".tmp";
    FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) {
        error = LangString_BOOK_BOOKMARK_CANNOT_SAVE_BOOKMARKS_CHECK_THE_SD_CARD;
        return false;
    }
    bool ok = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    ok = std::fflush(file) == 0 && ok;
#ifdef _WIN32
    if (ok && _commit(fileno(file)) != 0) {
        ok = false;
    }
#else
    if (ok && fsync(fileno(file)) != 0 && errno != ENOSYS) {
        ok = false;
    }
#endif
    if (std::fclose(file) != 0) {
        ok = false;
    }
    if (!ok) {
        std::remove(temporary.c_str());
        error = LangString_BOOK_BOOKMARK_CANNOT_SAVE_BOOKMARKS_CHECK_THE_SD_CARD;
        return false;
    }
    int renamed = std::rename(temporary.c_str(), path_.c_str());
    if (renamed != 0 && (errno == EEXIST || errno == EACCES)) {
        // FAT/Windows cannot replace an existing destination with rename.
        // The complete, synced temporary remains recoverable across this gap.
        struct stat old{};
        if (stat(path_.c_str(), &old) == 0 && S_ISREG(old.st_mode) && std::remove(path_.c_str()) == 0) {
            renamed = std::rename(temporary.c_str(), path_.c_str());
        }
    }
    if (renamed != 0) {
        error = LangString_BOOK_BOOKMARK_CANNOT_SAVE_BOOKMARKS_CHECK_THE_SD_CARD;
        return false;
    }
    return true;
}

bool BookBookmarkStore::Add(BookBookmark entry, std::string& error) {
    try {
        if (!SourceBefore(entry.start, entry.end) || entry.excerpt.size() > kMaxExcerptBytes) {
            error = LangString_BOOK_BOOKMARK_NO_VALID_TEXT_POSITION;
            return false;
        }
        if (entries_.size() >= kMaxBookmarks) {
            error = LangString_BOOK_BOOKMARK_BOOKMARK_LIMIT_REACHED_256;
            return false;
        }
        uint32_t last = 0;
        for (const auto& other : entries_) {
            last = std::max(last, other.id);
        }
        if (last == std::numeric_limits<uint32_t>::max()) {
            error = LangString_BOOK_BOOKMARK_NO_MORE_BOOKMARK_IDS_AVAILABLE;
            return false;
        }
        entry.id = last + 1;
        auto updated = entries_;
        updated.push_back(std::move(entry));
        std::sort(updated.begin(), updated.end(),
                  [](const BookBookmark& a, const BookBookmark& b) { return a.id > b.id; });
        if (!Save(updated, error)) {
            return false;
        }
        entries_.swap(updated);
        return true;
    } catch (const std::bad_alloc&) {
        error = LangString_BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_SAVE_BOOKMARKS;
        return false;
    }
}

bool BookBookmarkStore::Remove(const std::vector<uint32_t>& ids, std::string& error) {
    try {
        auto updated = entries_;
        updated.erase(std::remove_if(updated.begin(), updated.end(),
                                     [&](const BookBookmark& entry) {
                                         return std::find(ids.begin(), ids.end(), entry.id) != ids.end();
                                     }),
                      updated.end());
        if (!Save(updated, error)) {
            return false;
        }
        entries_.swap(updated);
        return true;
    } catch (const std::bad_alloc&) {
        error = LangString_BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_REMOVE_BOOKMARKS;
        return false;
    }
}
