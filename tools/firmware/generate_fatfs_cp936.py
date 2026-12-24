"""从当前 ESP-IDF FatFS 表生成 CP936 只读区间和分块映射。"""
import argparse
from pathlib import Path
import re
import struct


def narrow_base(values, bits):
    """选择指定位宽可覆盖最多映射值的数值区间。"""
    ordered = sorted(values)
    base, count, end = 0, 0, 0
    for start, value in enumerate(ordered):
        while end < len(ordered) and ordered[end] - value < (1 << bits):
            end += 1
        if end - start > count:
            base, count = value, end - start
    return base


def read_pairs(source, name):
    body = re.search(r"\b" + name + r"\[\]\s*=\s*\{(.*?)\};", source, re.S)[1]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    values = [int(value.strip(), 0) for value in body.split(",") if value.strip()]
    pairs = dict(zip(values[::2], values[1::2]))
    pairs.pop(0, None)
    return pairs


def extract_ranges(pairs):
    """分离至少 8 项连续递增的映射，其余映射按块存储。"""
    keys = sorted(pairs)
    ranges = []
    start = 0
    while start < len(keys):
        first = keys[start]
        value = pairs[first]
        end = start + 1
        while end < len(keys):
            distance = end - start
            if keys[end] != first + distance or pairs[keys[end]] != value + distance:
                break
            end += 1
        if end - start >= 8:
            ranges.append((first, keys[end - 1], value))
            for key in keys[start:end]:
                del pairs[key]
        start = end
    return ranges


def pack_values(values, bits):
    packed = sum(value << (index * bits) for index, value in enumerate(values))
    return packed.to_bytes((len(values) * bits + 7) // 8, "little")


def compact_blocks(pairs):
    offsets = []
    blocks = bytearray()
    for base in range(0, 65536, 64):
        entries = [(bit, pairs[base + bit]) for bit in range(64) if base + bit in pairs]
        if not entries:
            offsets.append(0xffff)
            continue
        mask = sum(1 << bit for bit, _ in entries)
        values = [value for _, value in entries]
        best = struct.pack(f"<Q{len(values)}H", mask, *values)
        mode = 0
        anchor = min(values)
        bits = (max(values) - anchor).bit_length()
        packed = struct.pack("<QHB", mask, anchor, bits)
        packed += pack_values([value - anchor for value in values], bits)
        if (len(packed) + 1) // 2 < (len(best) + 1) // 2:
            best, mode = packed, 2
        for bits in range(1, 16):
            anchor = narrow_base(values, bits)
            narrow_mask = 0
            narrow, wide = [], []
            for bit, value in entries:
                delta = value - anchor
                if 0 <= delta < (1 << bits):
                    narrow_mask |= 1 << bit
                    narrow.append(delta)
                else:
                    wide.append(value)
            packed = struct.pack("<QQHB", mask, narrow_mask, anchor, bits)
            packed += pack_values(narrow, bits)
            packed += struct.pack(f"<{len(wide)}H", *wide)
            if (len(packed) + 1) // 2 < (len(best) + 1) // 2:
                best, mode = packed, 1

        # 偏移以 16 位字为单位，高两位区分原值、混合差值和全差值块。
        offset = len(blocks) // 2
        if offset >= 0x4000:
            raise ValueError("CP936 table exceeds 14-bit block offset")
        offsets.append(offset | (mode << 14))
        blocks.extend(best)
        if len(blocks) % 2:
            blocks.append(0)
    return offsets, blocks


def c_array(name, c_type, values, width):
    lines = [f"static const {c_type} {name}[] = {{"]
    lines.extend("    " + ", ".join(f"0x{v:0{width}x}" for v in values[i:i + 16]) + ","
                 for i in range(0, len(values), 16))
    return "\n".join(lines + ["};", ""])


def generate(source):
    # 保留上游数据的授权声明；大小写转换仍由 SDK 原模块提供。
    output = source[:source.index('#include "ff.h"')]
    output += '#include <stdint.h>\n#include <string.h>\n#include "ff.h"\n\n'
    output += '#if FF_CODE_PAGE != 936\n#error "Compact FatFS table requires CP936"\n#endif\n\n'
    output += '''typedef struct {
    uint16_t first; // 输入区间起点
    uint16_t last;  // 输入区间终点，含边界
    uint16_t value; // 起点对应的输出值
} Cp936Range;

'''
    for source_name, name in (("uni2oem936", "kCp936Unicode"), ("oem2uni936", "kCp936Oem")):
        pairs = read_pairs(source, source_name)
        ranges = extract_ranges(pairs)
        offsets, blocks = compact_blocks(pairs)
        output += f"static const Cp936Range {name}Ranges[] = {{\n"
        output += "".join(f"    {{0x{first:04x}, 0x{last:04x}, 0x{value:04x}}},\n" for first, last, value in ranges)
        output += "};\n\n"
        output += c_array(name + "Offsets", "uint16_t", offsets, 4)
        output += c_array(name + "Blocks", "uint8_t", blocks, 2)
    output += r'''
static WCHAR Cp936LookupRange(uint16_t code, const Cp936Range *ranges, unsigned count)
{
    unsigned start = 0;
    while (start < count) {
        unsigned mid = start + (count - start) / 2;
        const Cp936Range *range = &ranges[mid];
        if (code < range->first) {
            count = mid;
        } else if (code > range->last) {
            start = mid + 1;
        } else {
            return (WCHAR)(range->value + code - range->first);
        }
    }
    return 0;
}

static uint16_t Cp936ReadBits(const uint8_t *values, unsigned index, unsigned bits)
{
    unsigned position = index * bits;
    unsigned shift = position & 7;
    const uint8_t *entry = values + (position >> 3);
    uint32_t value = 0;
    for (unsigned byte = 0; byte * 8 < shift + bits; ++byte) {
        value |= (uint32_t)entry[byte] << (byte * 8);
    }
    return (uint16_t)((value >> shift) & ((UINT32_C(1) << bits) - 1));
}

static WCHAR Cp936LookupBlock(uint16_t code, const uint16_t *offsets, const uint8_t *blocks)
{
    uint16_t offset = offsets[code >> 6];
    if (offset == UINT16_MAX) {
        return 0;
    }
    const uint8_t *block = blocks + (uint32_t)(offset & 0x3fff) * 2;
    uint64_t mask;
    memcpy(&mask, block, sizeof(mask));
    uint64_t bit = UINT64_C(1) << (code & 63);
    if ((mask & bit) == 0) {
        return 0;
    }
    const uint8_t *entry;
    unsigned mode = offset >> 14;
    if (mode != 0) {
        uint64_t narrow_mask;
        const uint8_t *base = block + sizeof(mask);
        if (mode == 1) {
            memcpy(&narrow_mask, base, sizeof(narrow_mask));
            base += sizeof(narrow_mask);
        } else {
            narrow_mask = mask;
        }
        uint16_t anchor;
        memcpy(&anchor, base, sizeof(anchor));
        unsigned bits = base[sizeof(anchor)];
        const uint8_t *values = base + sizeof(anchor) + 1;
        if (narrow_mask & bit) {
            unsigned index = __builtin_popcountll(narrow_mask & (bit - 1));
            return (WCHAR)(anchor + Cp936ReadBits(values, index, bits));
        }
        unsigned narrow_count = __builtin_popcountll(narrow_mask);
        unsigned wide_index = __builtin_popcountll((mask & ~narrow_mask) & (bit - 1));
        entry = values + (narrow_count * bits + 7) / 8 + wide_index * sizeof(uint16_t);
    } else {
        unsigned index = __builtin_popcountll(mask & (bit - 1));
        entry = block + sizeof(mask) + index * sizeof(uint16_t);
    }
    uint16_t value;
    memcpy(&value, entry, sizeof(value));
    return value;
}

/** @brief 保持 FatFS 的 Unicode 转 CP936 接口及错误返回值。 */
WCHAR __wrap_ff_uni2oem(DWORD unicode, WORD codepage)
{
    if (unicode < 0x80) {
        return (WCHAR)unicode;
    }
    if (unicode >= 0x10000 || codepage != 936) {
        return 0;
    }
    WCHAR value = Cp936LookupRange((uint16_t)unicode, kCp936UnicodeRanges,
                                   sizeof(kCp936UnicodeRanges) / sizeof(kCp936UnicodeRanges[0]));
    return value ? value : Cp936LookupBlock((uint16_t)unicode, kCp936UnicodeOffsets, kCp936UnicodeBlocks);
}

/** @brief 保持 FatFS 的 CP936 转 Unicode 接口及错误返回值。 */
WCHAR __wrap_ff_oem2uni(WCHAR oem, WORD codepage)
{
    if (oem < 0x80) {
        return oem;
    }
    if (codepage != 936) {
        return 0;
    }
    WCHAR value = Cp936LookupRange(oem, kCp936OemRanges, sizeof(kCp936OemRanges) / sizeof(kCp936OemRanges[0]));
    return value ? value : Cp936LookupBlock(oem, kCp936OemOffsets, kCp936OemBlocks);
}
'''
    return output


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    args.output.write_text(generate(args.input.read_text(encoding="utf-8")), encoding="utf-8", newline="\n")
