"""将快捷控制固定图标按原尺寸打包为 A1 透明蒙版，颜色由绘制端设置。"""

import argparse
from pathlib import Path

from PIL import Image

from generate_home_icon_pixels import emit_mask


def generate(assets, output):
    lines = ['// 由 tools/assets/generate_quick_control_icons.py 生成；保留原始尺寸及透明留白。',
             '#include "quick_control_icons.h"']
    for filename, symbol in [('cat_paw.png', 'kQuickCatPawImage'),
                             ('light.png', 'kQuickBrightnessMask'),
                             ('color_temp.png', 'kQuickColorTempMask'),
                             ('theme_day.png', 'kQuickThemeDayMask'),
                             ('theme_night.png', 'kQuickThemeNightMask')]:
        with Image.open(assets / filename) as source:
            image = source.convert('RGBA')
            emit_mask(lines, symbol, image.getchannel('A').tobytes(), image.width, image.height, static=False)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text('\n'.join(lines) + '\n', encoding='utf8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--assets', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    generate(args.assets, args.output)
