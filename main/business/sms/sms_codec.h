#pragma once
#include <cstddef>
#include <string>

/** @brief 生成会话键，仅合并中国大陆手机号码的国家码前缀。 */
std::string SmsNormalizeNumber(const std::string& number);

/** @brief 将 UTF-8 编码为 UCS2；非法或补充平面字符替换为问号，超长时设置截断标记。 */
std::string SmsUtf8ToUcs2Hex(const std::string& text, size_t max_chars, bool* truncated = nullptr);

/** @brief 解码明确采用 UCS2 的模组字段；格式错误返回 false，不修改输出。 */
bool SmsDecodeUcs2(const std::string& hex, std::string& text);

/** @brief 生成最多指定字符数的单行预览，不截断 UTF-8 字符。 */
std::string SmsMakePreview(const std::string& text, size_t max_chars = 40);
