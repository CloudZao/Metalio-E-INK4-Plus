#pragma once

#include <atomic>
#include <ft2build.h>
#include FT_FREETYPE_H

/** @brief 从 SD 打开 FreeType 字体；同源字号共享有界文件读窗口，transient 模式不长期占用文件句柄。 */
bool TtfOpenFace(FT_Library library, const char* path, FT_Face* face, std::atomic<bool>* io_failed = nullptr,
                 FT_Error* error = nullptr, bool transient = false);

struct TtfFaceFontStream;

class TtfFaceGlyphReadScope {
public:
    /** @brief 允许当前字形请求复用按需打开的系统字体文件；空字体不启用。 */
    explicit TtfFaceGlyphReadScope(FT_Face face);

    /** @brief 关闭字形请求持有的文件并归还 SD 访问权限。 */
    ~TtfFaceGlyphReadScope();

    TtfFaceGlyphReadScope(const TtfFaceGlyphReadScope&) = delete;
    TtfFaceGlyphReadScope& operator=(const TtfFaceGlyphReadScope&) = delete;

private:
    TtfFaceFontStream* stream_ = nullptr;
};
