"""将应用内嵌固定图标按原尺寸打包为整图 zlib 压缩的 A1 蒙版。"""

import argparse
import zlib
from pathlib import Path

from PIL import Image


def pack_a1(pixels, width, height):
    if len(pixels) != width * height:
        raise ValueError('像素数量与尺寸不一致')
    stride = (width + 7) // 8
    packed = bytearray(stride * height)
    for y in range(height):
        for x in range(width):
            if pixels[y * width + x] >= 128:
                packed[y * stride + x // 8] |= 0x80 >> (x % 8)
    return bytes(packed)


def emit_mask(lines, symbol, pixels, width, height, static=True, alpha8=False):
    stride = width if alpha8 else (width + 7) // 8
    flags = 'LV_IMAGE_FLAGS_USER8 | LV_IMAGE_FLAGS_USER7'
    if alpha8:
        flags += ' | LV_IMAGE_FLAGS_USER6'
    packed = zlib.compress(pixels if alpha8 else pack_a1(pixels, width, height), 9)
    lines.append(f'alignas(4) static const uint8_t {symbol}Pixels[] = {{')
    lines.extend(','.join(map(str, packed[i:i + 32])) + ',' for i in range(0, len(packed), 32))
    lines.append('};')
    linkage = 'static ' if static else ''
    lines.append(f'{linkage}const lv_image_dsc_t {symbol} = {{ .header = {{'
                 '.magic=LV_IMAGE_HEADER_MAGIC, .cf=LV_COLOR_FORMAT_RAW, '
                 f'.flags={flags}, '
                 f'.w={width}, .h={height}, .stride={stride}, .reserved_2=0}}, '
                 f'.data_size=sizeof({symbol}Pixels), .data={symbol}Pixels, '
                 '.reserved=nullptr, .reserved_2=nullptr };')


def generate(asset_dir, output, override_dir=None, pixel_dir=None):
    lines = ['// 由 tools/assets/generate_home_icon_pixels.py 生成；A1 蒙版保留原尺寸及透明留白。',
             '#include <cstring>', '#include "home_icon_source.h"']
    paths = {path.name: path for path in Path(asset_dir).glob('ic_app_home_*.png')}
    for name in ('ic_app_test_pass.png', 'ic_app_test_fail.png'):
        paths[name] = Path(asset_dir) / name
    calendar = Path(asset_dir) / 'ic_s_standby_calendar.png'
    if calendar.is_file():
        paths[calendar.name] = calendar
    if override_dir:
        paths.update({path.name: path for path in Path(override_dir).glob('ic_app_home_*.png')})
    if pixel_dir:
        paths.update({path.name: path for path in Path(pixel_dir).glob('ic_px_*.png')})
    entries = []
    for path in sorted(paths.values(), key=lambda path: path.name):
        with Image.open(path) as source:
            image = source.convert('RGBA')
            rgba = image.tobytes()
            if any(rgba[i + 3] >= 128 and any(value >= 128 for value in rgba[i:i + 3])
                   for i in range(0, len(rgba), 4)):
                # 非黑色资源沿用资源分区解码，不将其误处理为透明蒙版。
                continue
            emit_mask(lines, path.stem, rgba[3::4], image.width, image.height)
        entries.append(path.stem)
    lines.extend(['const void* HomeIconSource(const char* path) {',
                  '    if (!path) return nullptr;'])
    for name in entries:
        lines.append(f'    if (std::strcmp(path, "A:{name}.spng") == 0) '
                     f'return HomeIconDecoderReady() ? static_cast<const void*>(&{name}) : path;')
    lines.extend(['    return path;', '}'])
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    result = '\n'.join(lines) + '\n'
    if not output.exists() or output.read_text(encoding='utf8') != result:
        output.write_text(result, encoding='utf8')
    print('Compressed A1 home icons:', len(entries))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--assets', required=True)
    parser.add_argument('--output', required=True)
    parser.add_argument('--override-dir')
    parser.add_argument('--pixel-dir')
    args = parser.parse_args()
    generate(args.assets, args.output, args.override_dir, args.pixel_dir)
