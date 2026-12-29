# SPDX-License-Identifier: GPL-3.0-only
"""验证用户自己的原版 GDL 对话库及其他启动资源；只输出结构统计，不分发正文。"""
import argparse
import collections
import ctypes as C
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import zipfile

SOURCE = Path(__file__).resolve().parents[1]
ROOT = SOURCE.parent
FILES = ('data/resource/scp.gdl', 'resource/npc.gdl', 'environment.dat',
         'fongyung.ini', 'data/scripts/auto001.scp')

class View(C.Structure):
    # 与 C 中借用只读缓冲区的结构一致；缓冲区的生命周期由测试调用者管理。
    _fields_ = [('bytes', C.c_void_p), ('size', C.c_size_t), ('count', C.c_uint32)]

def build(cc):
    # 使用已有编码探针生成的标准映射；每次独立重新生成，不依赖历史缓存。
    subprocess.run([sys.executable, str(SOURCE/'tools/text_probe.py'), '--cc', cc], check=True)
    out = ROOT/'.build/asset_probe'
    out.mkdir(parents=True, exist_ok=True)
    lib = out/('gdl_text.dll' if sys.platform == 'win32' else 'gdl_text.so')
    subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-shared',
                    *([] if sys.platform == 'win32' else ['-fPIC']),
                    '-I'+str(ROOT/'.build/text_probe'), str(SOURCE/'src/text_codec.c'),
                    str(SOURCE/'src/gdl_text.c'), '-o', str(lib)], check=True)
    api = C.CDLL(str(lib))
    api.fy_gdl_open.argtypes = [C.POINTER(View), C.c_void_p, C.c_size_t]
    api.fy_gdl_entry.argtypes = [C.POINTER(View), C.c_uint32, C.POINTER(C.c_void_p),
        C.POINTER(C.c_size_t), C.POINTER(C.c_void_p), C.POINTER(C.c_size_t)]
    api.fy_gdl_decode.argtypes = [C.POINTER(View), C.c_uint32, C.c_uint, C.c_void_p,
        C.c_size_t, C.POINTER(C.c_size_t)]
    for name in ('fy_gdl_open', 'fy_gdl_entry', 'fy_gdl_decode'):
        getattr(api, name).restype = C.c_int
    return api

def verify_gdl(api, raw):
    # 独立 Python 解析作为原生索引及编码结果的对照，不使用 C 的解析结果建立预期。
    magic, start, version, count, stride = struct.unpack_from('<5I', raw)
    assert (magic,start,version,stride)==(0x1234,20,1,16)
    rows = [struct.unpack_from('<12sI',raw,start+i*stride) for i in range(count)]
    offsets = [r[1] for r in rows]+[len(raw)]
    names = collections.Counter()
    ends = collections.Counter()
    extensions = collections.Counter()
    big5_failed = utf8_failed = total = 0
    src = C.create_string_buffer(raw)
    view = View()
    assert api.fy_gdl_open(C.byref(view),src,len(raw))==0 and view.count==count
    for i,(name,offset) in enumerate(rows):
        key = name.split(b'\0',1)[0]
        text = raw[offset:offsets[i+1]]
        expected = text.decode('cp950',errors='strict')
        assert expected.encode('cp950')==text
        names[key]+=1
        ends['#/' if text.endswith(b'#/') else 'LF/' if text.endswith(b'\n/') else '/' if text.endswith(b'/') else '其他']+=1
        try: text.decode('big5',errors='strict')
        except UnicodeDecodeError: big5_failed+=1
        try: text.decode('utf-8',errors='strict')
        except UnicodeDecodeError: utf8_failed+=1
        # 逐个字符边界定位扩展字节，不能把汉字尾字节当作另一个字符。
        j=0
        while j<len(text):
            width=1 if text[j]<128 else 2
            token=text[j:j+width]; j+=width
            try: token.decode('big5',errors='strict')
            except UnicodeDecodeError: extensions[token.hex().upper()]+=1
        n=C.c_size_t(); t=C.c_size_t(); p=C.c_void_p(); q=C.c_void_p()
        assert api.fy_gdl_entry(C.byref(view),i,C.byref(p),C.byref(n),C.byref(q),C.byref(t))==0
        assert C.string_at(p,n.value)==key and C.string_at(q,t.value)==text
        for fmt,codec in ((8,'utf-8'),(16,'utf-16le')):
            data=expected.encode(codec)
            assert api.fy_gdl_decode(C.byref(view),i,fmt,None,0,C.byref(n))==0 and n.value==len(data)
            buf=(C.c_ubyte*(len(data)+1))(*([0xcc]*(len(data)+1)))
            if data:
                assert api.fy_gdl_decode(C.byref(view),i,fmt,buf,len(data)-1,C.byref(n))==2
                assert all(x==0xcc for x in buf)
            assert api.fy_gdl_decode(C.byref(view),i,fmt,buf,len(data),C.byref(n))==0
            assert bytes(buf[:n.value])==data and buf[n.value]==0xcc
            total+=1
    # 用真实结构派生损坏样本，验证非法文件被拒绝；原始文件不写入。
    bad=[]
    for pos,value in ((0,0),(4,21),(8,2),(12,0xffffffff),(16,0),(32,0),(48,offsets[0])):
        b=bytearray(raw); struct.pack_into('<I',b,pos,value); bad.append(bytes(b))
    b=bytearray(raw); b[20:32]=b'A'*12; bad.append(bytes(b))
    bad += [raw[:19],raw[:20+count*16]]
    for b in bad:
        assert api.fy_gdl_open(C.byref(view),C.create_string_buffer(b),len(b))==1 and not view.bytes
    # 目录合法但正文含非法字节时，应在转换阶段报告失败，不能输出替代字符。
    corrupted=bytearray(raw); corrupted[offsets[0]]=0xff
    bad_text=C.create_string_buffer(bytes(corrupted))
    assert api.fy_gdl_open(C.byref(view),bad_text,len(corrupted))==0
    n=C.c_size_t(123); buf=(C.c_ubyte*8)(*([0xcc]*8))
    assert api.fy_gdl_decode(C.byref(view),0,8,buf,len(buf),C.byref(n))==1
    assert n.value==0 and all(x==0xcc for x in buf)
    assert api.fy_gdl_open(C.byref(view),src,len(raw))==0
    n=C.c_size_t(123)
    assert api.fy_gdl_decode(C.byref(view),count,8,None,0,C.byref(n))==1 and n.value==0
    return {'records':count,'index_end':offsets[0],'body_bytes':len(raw)-offsets[0],
            'distinct_names':len(names),'duplicate_name_groups':sum(v>1 for v in names.values()),
            'strict_cp950_roundtrip':count,'big5_failed_records':big5_failed,
            'utf8_failed_records':utf8_failed,'cp950_extension_byte_pairs':dict(extensions),
            'record_endings':dict(ends),'native_decoding_comparisons':total,'malformed_rejected':len(bad),'invalid_body_rejected':True,'out_of_range_rejected':True}

def inspect_other(name,raw):
    # 只记录能由实际字节证明的格式，不猜测未知字段的用途。
    if name=='environment.dat':
        n,unknown=struct.unpack_from('<II',raw,32)
        assert 40+n*20<=len(raw)
        rows=[struct.unpack_from('<12sII',raw,40+i*20) for i in range(n)]
        assert rows[0][1]==40+n*20 and all(a[1]+a[2]==b[1] for a,b in zip(rows,rows[1:]))
        assert rows[-1][1]+rows[-1][2]==len(raw)
        return {'header_signature':raw[:32].split(b'\0',1)[0].decode('ascii').rstrip(' '),'records':n,
                'unknown_header_word':unknown,'index_end':40+n*20,'payload_sizes':dict(collections.Counter(r[2] for r in rows))}
    if name=='fongyung.ini':
        return {'binary':True,'signature':raw[:22].decode('ascii'),'size':len(raw),
                'nonzero_offsets_after_signature':[i for i in range(22,len(raw)) if raw[i]]}
    return {'binary':True,'header_words':list(struct.unpack_from('<4I',raw)),
            'nul_bytes':raw.count(0),'field_semantics_confirmed':False}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('assets',type=Path,help='包含五个原始文件的 ZIP 或游戏根目录')
    p.add_argument('--cc',default='gcc')
    args=p.parse_args()
    api=build(args.cc)
    # ZIP 内直接读取指定文件，不解包未知路径，也不修改用户文件。
    if args.assets.is_dir():
        data={n:(args.assets/n).read_bytes() for n in FILES}
    else:
        with zipfile.ZipFile(args.assets) as z:
            data={n:z.read(n) for n in FILES}
    report={'compiler':args.cc,'files':{}}
    for name,raw in data.items():
        result=verify_gdl(api,raw) if name.endswith('.gdl') else inspect_other(name,raw)
        report['files'][name]={'bytes':len(raw),'sha256':hashlib.sha256(raw).hexdigest(),**result}
    report['status']='PASS'
    out=ROOT/'.build/asset_probe'/('report_'+Path(args.cc).name+'.json')
    out.write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    print(json.dumps(report,ensure_ascii=False,indent=2))

if __name__=='__main__':
    main()
