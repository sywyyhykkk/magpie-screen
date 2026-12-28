"""Build firmware grayscale glyphs and RGBA icons. Requires Pillow and resvg-py.
Generated assets are committed; normal firmware builds need neither dependency.
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import io, re, resvg_py
root = Path(__file__).resolve().parents[1]
ascii_chars = ''.join(chr(i) for i in range(32, 127))
chars = ascii_chars + '剩余额度数据不可用实时路由等待请求今日概览费用估算缓存命中率输出速度供应商输入成功全部来源含读取暂无账号已结束失败连接断开下限其他多客户端次未计价正在响应·＋≈≥秒'
# The smaller fonts also render dynamic labels, network settings and the access code.
# Keep the two display sizes limited to their actual numeric formats.
font_chars = {
    18: chars,
    22: chars,
    28: ascii_chars,
    42: '0123456789.-KMB',  # compactNumber() and the missing-value placeholder
    88: '0123456789.-%',    # quota, charging percentage and missing values
}
lines = ['#pragma once', '#include <stdint.h>', 'struct UiGlyph { uint32_t code, offset; uint16_t w, h, advance; int16_t x, y; };', 'struct UiFont { const uint8_t *pixels; const UiGlyph *glyphs; uint16_t count, size; };']
for size, selected in font_chars.items():
    font = ImageFont.truetype('/System/Library/Fonts/STHeiti Medium.ttc', size)
    pixels, glyphs = [], []
    for ch in sorted(set(selected)):
        x0,y0,x1,y1 = font.getbbox(ch, anchor='ls')
        w,h = max(0,x1-x0),max(0,y1-y0)
        im=Image.new('L',(max(1,w),max(1,h)))
        ImageDraw.Draw(im).text((-x0,-y0),ch,font=font,fill=255,anchor='ls')
        glyphs.append((ord(ch),len(pixels),w,h,round(font.getlength(ch)),x0,y0))
        pixels.extend(im.getdata() if w*h else [])
    lines += [f'static const uint8_t uiPixels{size}[] = {{'+','.join(map(str,pixels))+'};', f'static const UiGlyph uiGlyphs{size}[] = {{'+','.join('{'+','.join(map(str,g))+'}' for g in glyphs)+'};',f'static const UiFont uiFont{size} = {{uiPixels{size},uiGlyphs{size},{len(glyphs)},{size}}};']
lines += ['struct UiIcon { const uint8_t *rgba; int size; };']
for name in ['magpie','chatgpt','claude','cursor','gemini']:
    # Some resvg versions clip viewBox-only and 1em icons when dimensions
    # are passed as render options. Set the SVG viewport before rasterizing.
    svg = (root/f'src/assets/{name}.svg').read_text()
    tag, body = svg.split('>', 1)
    tag = re.sub(r' (?:width|height)="[^"]+"', '', tag)
    # Only the routing hub uses the larger icon.
    for size in ((32, 40) if name == 'magpie' else (32,)):
        dim = size * 3
        source = f'{tag} width="{dim}" height="{dim}">{body}'
        raw = resvg_py.svg_to_bytes(svg_string=source, skip_system_fonts=True)
        image = Image.open(io.BytesIO(raw)).convert('RGBA')
        if image.size != (dim, dim) or not image.getbbox():
            raise ValueError(f'Invalid raster for {name} at {size}px')
        im = image.resize((size, size), Image.Resampling.LANCZOS)
        if name == 'magpie':
            im.putdata([(157,235,98,a) for r,g,b,a in im.getdata()])
        lines += [f'static const uint8_t iconPixels_{name}{size}[] = {{'+','.join(map(str,im.tobytes()))+'};',f'static const UiIcon icon_{name}{size} = {{iconPixels_{name}{size},{size}}};']
(root/'firmware/src/ui_assets.h').write_text('\n'.join(lines)+'\n')
