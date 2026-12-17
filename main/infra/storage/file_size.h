#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

enum class FileSizeStyle : uint8_t {
    RoundedKilobytes, // 小于 MB 时按 KB 向上取整，GB 保留一位小数
    Bytes, // 小于 KB 时显示字节，KB 四舍五入，GB 保留两位小数
};

/** @brief 按指定界面规则格式化字节数，默认沿用书架的 KB、MB、GB 显示方式。 */
inline void FormatFileSize(char* buf, size_t buf_size, uint64_t bytes,
                           FileSizeStyle style = FileSizeStyle::RoundedKilobytes) {
    if (style == FileSizeStyle::Bytes && bytes < 1024) {
        std::snprintf(buf, buf_size, "%llu B", static_cast<unsigned long long>(bytes));
    } else if (style == FileSizeStyle::RoundedKilobytes && bytes < 1024 * 1024) {
        const unsigned kb = static_cast<unsigned>((bytes + 1023) / 1024);
        std::snprintf(buf, buf_size, "%u KB", kb);
    } else {
        const bool gb = bytes >= 1024ull * 1024 * 1024;
        const bool mb = bytes >= 1024ull * 1024;
        const double divisor = gb ? 1024.0 * 1024 * 1024 : (mb ? 1024.0 * 1024 : 1024.0);
        const int decimals = gb ? (style == FileSizeStyle::Bytes ? 2 : 1) : (mb ? 1 : 0);
        std::snprintf(buf, buf_size, "%.*f %s", decimals, bytes / divisor, gb ? "GB" : (mb ? "MB" : "KB"));
    }
}

/** @brief 按书架的 KB、MB、GB 规则返回文件大小字符串。 */
inline std::string FormatFileSizeString(uint64_t bytes) {
    char buf[32];
    FormatFileSize(buf, sizeof(buf), bytes);
    return buf;
}
