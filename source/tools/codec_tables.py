# SPDX-License-Identifier: GPL-3.0-only
"""从 Python 标准字符表生成独立宿主使用的映射，不读取游戏内容。"""
import unicodedata


def generate_tables(out):
    out.mkdir(parents=True, exist_ok=True)
    # 只从标准编解码器生成映射，不读取游戏内容；非法字节对映射为零。
    rows = []
    for a in range(0x81, 0xff):
        row = []
        for b in range(256):
            try:
                text = bytes([a, b]).decode('cp950', errors='strict')
                assert len(text) == 1 and 0 < ord(text) < 0x10000
                row.append(ord(text))
            except UnicodeDecodeError:
                row.append(0)
        rows.append('    {' + ','.join(f'0x{x:04x}' for x in row) + '},')
    (out / 'cp950_table.inc').write_text('static const uint16_t cp950_table[126][256] = {\n' + '\n'.join(rows) + '\n};\n', encoding='ascii')
    # Python 编码器决定重复 Unicode 字符的首选字节，不反向猜测解码表。
    rev=[]
    typ=[]
    lower=[]
    upper=[]
    for u in range(65536):
        c=chr(u)
        try:
            b=c.encode('cp950','strict')
            v=int.from_bytes(b,'big') if len(b)<=2 else 0
        except UnicodeEncodeError:
            v=0
        rev.append(v)
        cat=unicodedata.category(c)
        # CTYPE1 的近似实现仅供诊断；不是 Windows NLS 表的逐项复刻。
        t=(1 if cat=='Lu' else 0)|(2 if cat=='Ll' else 0)|(4 if cat=='Nd' else 0)
        if c.isspace(): t|=8
        if cat.startswith('P'): t|=16
        if cat=='Cc': t|=32
        if cat=='Zs' or c=='\t': t|=64
        if c in '0123456789abcdefABCDEF': t|=128
        if cat.startswith('L'): t|=256
        if cat not in ('Cn','Cs'): t|=512
        typ.append(t)
        a=c.lower(); b=c.upper()
        lower.append(ord(a) if len(a)==1 and ord(a)<65536 else u)
        upper.append(ord(b) if len(b)==1 and ord(b)<65536 else u)
    def arr(name,values):
        return 'static const uint16_t '+name+'[65536] = {\n'+',\n'.join(','.join(str(v) for v in values[i:i+32]) for i in range(0,65536,32))+'\n};\n'
    with (out/'cp950_table.inc').open('a',encoding='ascii') as f:
        f.write(arr('cp950_reverse',rev))
    (out/'unicode_locale.inc').write_text(arr('unicode_ctype',typ)+arr('unicode_lower',lower)+arr('unicode_upper',upper),encoding='ascii')
