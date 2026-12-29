# SPDX-License-Identifier: GPL-3.0-only
"""获取并校验固定上游源码，只在独立构建目录解包。"""
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import zipfile
import zlib
from download_support import candidates, download, verify_sha

UPSTREAM = Path(__file__).resolve().parents[1] / 'upstream'
from build_layout import build_state

CACHE = build_state(Path(__file__).resolve().parents[2]) / 'downloads'

def checked_entries(z, pin, name):
    # 对 ZIP 内相对路径和内容逐项校验，不能以镜像自报哈希代替。
    entries = {}
    roots = set()
    for info in z.infolist():
        path = PurePosixPath(info.filename)
        parts = path.parts
        if path.is_absolute() or '..' in parts or '\\' in info.filename or ':' in info.filename:
            raise ValueError('不安全的归档路径')
        if not parts:
            raise ValueError('空归档路径')
        roots.add(parts[0])
        if info.is_dir():
            continue
        if len(parts)<2 or (info.external_attr >> 16) & 0o170000 == 0o120000:
            raise ValueError('不支持的归档文件类型')
        rel = '/'.join(parts[1:])
        if rel in entries:
            raise ValueError('重复归档路径：'+rel)
        entries[rel] = info
    h = hashlib.sha256()
    for rel, info in sorted(entries.items()):
        h.update((rel+'\0'+hashlib.sha256(z.read(info)).hexdigest()+'\n').encode('utf-8'))
    if len(roots)!=1 or len(entries)!=pin['files'] or h.hexdigest()!=pin['tree_sha256']:
        raise ValueError(f'上游内容树不符：{name}；固定下载地址 {pin["url"]}')
    return entries

def source_archive(name):
    pin = json.loads((UPSTREAM/'sources.json').read_text(encoding='utf-8'))[name]
    archive = CACHE / pin.get('filename', name+'.zip')
    def verify(path):
        if 'sha256' in pin:
            verify_sha(pin['sha256'])(path)
        else:
            try:
                with zipfile.ZipFile(path) as z:
                    checked_entries(z,pin,name)
            except (zipfile.BadZipFile, RuntimeError, EOFError, zlib.error) as exc:
                raise ValueError('上游 ZIP 校验失败：'+str(exc)) from exc
    bundled = UPSTREAM / pin['bundled_gzip'] if pin.get('bundled_gzip') else None
    if pin.get('bundled'):
        bundled = UPSTREAM / 'bundled' / archive.name
    proxies = json.loads((UPSTREAM/'toolchain.json').read_text(encoding='utf-8')).get('github_proxy_fallbacks', [])
    return download(candidates(pin['url'], pin.get('mirrors', []), proxies), archive, verify,
                    bundled=bundled)

def extract_source(name, destination, upstream=UPSTREAM):
    # 解包时再次验证，确保读取的实际文件与固定内容树一致。
    pin = json.loads((upstream/'sources.json').read_text(encoding='utf-8'))[name]
    archive = source_archive(name)
    with zipfile.ZipFile(archive) as z:
        entries = checked_entries(z,pin,name)
        # 所有内容验证后才写入，统一目录名称以保持既有构建路径稳定。
        target = destination/name
        target.mkdir(parents=True, exist_ok=False)
        for rel, info in entries.items():
            path = target/rel
            path.parent.mkdir(parents=True, exist_ok=True)
            with z.open(info) as src, path.open('wb') as dst:
                shutil.copyfileobj(src,dst)
    return target
