"""按阅读主题的设计尺寸生成应用分区内嵌蒙版。"""

import argparse
from pathlib import Path

from PIL import Image, ImageChops, ImageOps

from generate_home_icon_pixels import emit_mask


def landscape_mask(image, compact):
    # 山水原图同时用亮度和透明度表现浓淡。只按黑度确定裁切范围，忽略透明边缘的噪点。
    ink = ImageChops.multiply(ImageOps.invert(image.convert('L')), image.getchannel('A'))
    bounds = ink.point(lambda p: 255 if p > 8 else 0).getbbox()
    if not bounds:
        raise ValueError('山水插图没有可见内容')
    ink = ink.crop(bounds)
    height = round(170 * 800 / 1216) if compact else 170
    width = round(ink.width * height / ink.height)
    ink = ink.resize((width, height), Image.Resampling.LANCZOS)
    if compact:
        return ink
    # 470 仅保留面板可显示的 16 阶灰度，降低应用分区占用。
    return ink.point(lambda p: ((p + 8) // 17) * 17)


def generate(assets, output, compact):
    lines = ['// 由 tools/assets/generate_reading_icons.py 生成。',
             '#include "ui/common/widgets/reading_assets.h"']
    app_frame = None
    for path in sorted(assets):
        illustration = path.parent.name == 'illustrations'
        landscape = illustration and path.stem == 'landscape'
        with Image.open(path) as image:
            alpha = landscape_mask(image, compact) if landscape else image.getchannel('A')
        if compact and not landscape:
            width = round(alpha.width * 480 / 684)
            height = round(alpha.height * (800 / 1216 if illustration else 480 / 684))
            alpha = alpha.resize((width, height), Image.Resampling.LANCZOS)
        if compact and illustration:
            # 单色屏直接二值化会丢失浅色竹叶和远山层次。
            alpha = alpha.convert('1', dither=Image.Dither.FLOYDSTEINBERG).convert('L')
        if path.parent.name == 'apps':
            # 设计稿导出的应用图标共用同一外框，沿框和图案之间的透明区域分离两层。
            inset = 8 if compact else 12
            inner = (inset, inset, alpha.width - inset, alpha.height - inset)
            frame = alpha.copy()
            frame.paste(0, inner)
            if app_frame is None:
                app_frame = frame
                emit_mask(lines, 'kReadingAppFrame', frame.tobytes(), frame.width, frame.height, static=False)
            elif frame != app_frame:
                raise ValueError(f'阅读主题应用外框不一致: {path.name}')
            alpha = alpha.crop(inner)
        symbol = 'kReading' + ''.join(word.capitalize() for word in path.stem.split('_'))
        emit_mask(lines, symbol, alpha.tobytes(), alpha.width, alpha.height, static=False,
                  alpha8=illustration and not compact)
    output.write_text('\n'.join(lines) + '\n', encoding='utf8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--assets', type=Path, nargs='+', required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--compact', action='store_true')
    args = parser.parse_args()
    generate(args.assets, args.output, args.compact)
