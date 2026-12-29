# SPDX-License-Identifier: GPL-3.0-only
"""独立检查原版 GDL 正文的 Unicode 字符覆盖及单色字形生成，不输出正文。"""
import argparse
import json
from pathlib import Path
import struct
import zipfile


def load_characters(path):
    # 只读取用户指定的两份 GDL。先校验索引，再按原版条目边界严格解码，
    # 避免把文件头、偏移字段或损坏字节误认为对话字符。
    chars = set()
    records = 0
    with zipfile.ZipFile(path) as archive:
        for name in ('data/resource/scp.gdl', 'resource/npc.gdl'):
            raw = archive.read(name)
            magic, start, version, count, stride = struct.unpack_from('<5I', raw)
            if (magic, start, version, stride) != (0x1234, 20, 1, 16) or start + count * stride > len(raw):
                raise ValueError('GDL 目录无效')
            offsets = [struct.unpack_from('<I', raw, start + i * stride + 12)[0] for i in range(count)]
            offsets.append(len(raw))
            if offsets[0] != start + count * stride or any(a > b for a, b in zip(offsets, offsets[1:])):
                raise ValueError('GDL 正文偏移无效')
            for a, b in zip(offsets, offsets[1:]):
                chars.update(c for c in raw[a:b].decode('cp950', errors='strict') if c.isprintable())
            records += count
    return chars, records


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('assets', type=Path)
    parser.add_argument('font', type=Path)
    parser.add_argument('--face', type=int, default=0, help='TTC 字体集合中的 face 索引')
    parser.add_argument('--pixels', type=int, default=16)
    args = parser.parse_args()
    if not 1 <= args.pixels <= 128:
        parser.error('像素尺寸必须为 1 至 128')
    # 此工具使用可选 Python FreeType 绑定，仅研究字体覆盖，不加入游戏依赖。
    import freetype
    chars, records = load_characters(args.assets)
    face = freetype.Face(str(args.font), index=args.face)
    face.set_pixel_sizes(0, args.pixels)
    missing = rendered = empty = 0
    flags = freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_MONO | freetype.FT_LOAD_MONOCHROME
    for char in sorted(chars):
        # 不把缺字时 FreeType 返回的 .notdef 方框误判为正确字形。
        if not face.get_char_index(ord(char)):
            missing += 1
            continue
        face.load_char(char, flags)
        bitmap = face.glyph.bitmap
        if bitmap.width and bitmap.rows:
            if bitmap.pixel_mode != freetype.FT_PIXEL_MODE_MONO or len(bitmap.buffer) != abs(bitmap.pitch) * bitmap.rows:
                raise ValueError('单色位图布局异常')
            rendered += 1
        else:
            # 空格之类的字符拥有合法字形索引，但无需绘制像素。
            empty += 1
    result = {'scope': '独立字体探针，非游戏渲染', 'family': face.family_name.decode('utf-8'),
              'font_file': args.font.name, 'face_index': args.face, 'pixels': args.pixels,
              'freetype_version': list(freetype.version()), 'records': records,
              'unique_printable_characters': len(chars), 'missing': missing,
              'monochrome_bitmaps': rendered, 'empty_bitmaps': empty,
              'cp950_extension_coverage': {f'U+{ord(c):04X}': bool(face.get_char_index(ord(c))) for c in ('銹', '裏')}}
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
