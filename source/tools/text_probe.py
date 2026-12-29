# SPDX-License-Identifier: GPL-3.0-only
"""生成 CP950 映射、编译原生转换器并进行穷举差分测试。"""
import argparse
import ctypes as C
from pathlib import Path
import subprocess
import sys
import json


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='gcc')
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1]
    out = source.parent / '.build' / 'text_probe'
    out.mkdir(parents=True, exist_ok=True)
    from codec_tables import generate_tables
    generate_tables(out)
    lib = out / ('text_codec.dll' if sys.platform == 'win32' else 'text_codec.so')
    subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-shared', *([] if sys.platform == 'win32' else ['-fPIC']), '-I'+str(out), str(source/'src/text_codec.c'), '-o', str(lib)], check=True)
    f = C.CDLL(str(lib)).fy_cp950_decode
    f.argtypes = [C.c_void_p, C.c_size_t, C.c_uint, C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t)]
    f.restype = C.c_int
    # 对全部单字节和双字节输入进行比较，包含无效组合和连续 ASCII。
    count = valid = invalid = 0
    for raw in (bytes([i]) for i in range(256)):
        count, valid, invalid = compare(f, raw, count, valid, invalid)
    for i in range(65536):
        count, valid, invalid = compare(f, i.to_bytes(2, 'big'), count, valid, invalid)
    for raw in (b'', b'abc\x00xyz', '繁體中文，字形測試：甲乙丙'.encode('cp950'), b'A\xa4', b'A\xffB'):
        count, valid, invalid = compare(f, raw, count, valid, invalid)
    # 反向测试覆盖全部 BMP 码元，包括代理码元和 CP950 扩展字形。
    encode=C.CDLL(str(lib)).fy_cp950_encode_utf16le
    encode.argtypes=[C.c_void_p,C.c_size_t,C.c_void_p,C.c_size_t,C.POINTER(C.c_size_t)]
    encode.restype=C.c_int
    reverse_valid=0
    for u in range(65536):
        raw=u.to_bytes(2,'little')
        try: expected=chr(u).encode('cp950','strict')
        except UnicodeEncodeError: expected=None
        buf=(C.c_ubyte*4)(*([0xcc]*4)); size=C.c_size_t()
        rc=encode(raw,2,None,0,C.byref(size))
        if expected is None:
            assert rc==1 and size.value==0
            assert encode(raw,2,buf,4,C.byref(size))==1 and bytes(buf)==b'\xcc'*4
        else:
            reverse_valid+=1
            assert rc==0 and size.value==len(expected)
            assert encode(raw,2,buf,len(expected)-1,C.byref(size))==2 and bytes(buf)==b'\xcc'*4
            assert encode(raw,2,buf,len(expected),C.byref(size))==0 and bytes(buf[:size.value])==expected and buf[size.value]==0xcc
    # UTF-16LE 字节数必须为偶数；长度查询也应拒绝损坏输入。
    assert encode(b'x',1,None,0,C.byref(size))==1
    result = {'inputs': count, 'reverse_inputs': 65536, 'reverse_valid': reverse_valid, 'valid': valid, 'invalid': invalid, 'output_formats': ['UTF-8', 'UTF-16LE'], 'reference': 'Python cp950 strict', 'python': sys.version, 'compiler': args.cc, 'status': 'PASS'}
    (out/'report.json').write_text(json.dumps(result, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    print(json.dumps(result, ensure_ascii=False))


def compare(f, raw, count, valid, invalid):
    try:
        expected = raw.decode('cp950', errors='strict')
    except UnicodeDecodeError:
        expected = None
    src = C.create_string_buffer(raw)
    for fmt, codec in ((8, 'utf-8'), (16, 'utf-16le')):
        n = C.c_size_t()
        rc = f(src, len(raw), fmt, None, 0, C.byref(n))
        buf = (C.c_ubyte * 256)(*([0xcc]*256))
        if expected is None:
            assert rc == 1 and n.value == 0
            assert f(src, len(raw), fmt, buf, len(buf), C.byref(n)) == 1 and all(x == 0xcc for x in buf)
            continue
        data = expected.encode(codec)
        assert rc == 0 and n.value == len(data)
        if data:
            assert f(src, len(raw), fmt, buf, len(data)-1, C.byref(n)) == 2 and all(x == 0xcc for x in buf)
        assert f(src, len(raw), fmt, buf, len(data), C.byref(n)) == 0
        assert bytes(buf[:n.value]) == data and buf[n.value] == 0xcc
    return count+1, valid+(expected is not None), invalid+(expected is None)


if __name__ == '__main__':
    main()
