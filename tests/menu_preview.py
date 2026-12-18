"""Compile the actual LPZ views on the host and replay their masks on a flat background."""
# SPDX-License-Identifier: GPL-3.0-or-later
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]


def render(cmd, atlas):
    result = Image.new('RGB', (3840, 2160), (7, 10, 14))
    draw = ImageDraw.Draw(result, 'RGBA')
    for k, a, b, c, d, p, col, q in struct.iter_unpack('<I4fI4sI', cmd):
        color = tuple(col)
        if k == 1:
            draw.rectangle((a, b, max(a, c - 1), max(b, d - 1)), fill=color)
        elif k == 2:
            width, = struct.unpack('<f', struct.pack('<I', p))
            draw.line((a, b, c, d), fill=color, width=round(width))
        elif k == 3:
            x, y = struct.unpack('<ff', struct.pack('<II', p, q))
            draw.polygon((a, b, c, d, x, y), fill=color)
        elif k == 4:
            r = c + d / 2
            draw.ellipse((a-r, b-r, a+r, b+r), outline=color, width=round(d))
        else:
            assert k == 5
            x, y = p & 65535, p >> 16
            assert x+c <= atlas.width and y+d <= atlas.height
            mask = atlas.crop((x, y, x+c, y+d))
            if color[3] != 255:
                mask = mask.point(lambda v: v*color[3]/255)
            result.paste(color[:3], (int(a), int(b), int(a+c), int(b+d)), mask)
    return result


def preview(out):
    out.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        exe = work/'menu'
        subprocess.run(['cc', '-std=gnu11', '-O1', '-I', ROOT/'source/mihawk',
                        ROOT/'tests/menu_preview.c', '-o', exe, '-lm'], check=True)
        subprocess.run([exe], cwd=work, check=True)
        for path in sorted(work.glob('*.cmd')):
            data = (work/(path.name[:2]+'-font.raw')).read_bytes()
            im = render(path.read_bytes(), Image.frombytes('L', (2048, len(data)//2048), data))
            im.resize((1920, 1080), Image.Resampling.BOX).save(out/(path.stem+'.png'))
        for path in work.glob('*.rgba'):
            data = path.read_bytes()
            im = Image.frombytes('RGBa', (1200, len(data)//4800), data)
            im.convert('RGBA').save(out/(path.stem+'.png'))


if __name__ == '__main__':
    preview(Path(sys.argv[1]))
