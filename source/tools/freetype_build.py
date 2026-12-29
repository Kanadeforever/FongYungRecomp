# SPDX-License-Identifier: GPL-3.0-only
"""校验固定 FreeType 源码并构建静态库，不依赖系统开发包。"""
import hashlib
import json
from pathlib import PurePosixPath
import shutil
import subprocess
import tarfile
from upstream_source import UPSTREAM, source_archive


def build_freetype(out, jobs, extract_only=False):
    # 原始发布归档以完整文件哈希校验，不允许链接、特殊文件或越界路径。
    pin = json.loads((UPSTREAM/'sources.json').read_text(encoding='utf-8'))['freetype-2.15.0']
    archive = source_archive('freetype-2.15.0')
    if not archive.is_file():
        raise FileNotFoundError(f'缺少 {archive}；请下载 {pin["url"]}')
    if hashlib.sha256(archive.read_bytes()).hexdigest() != pin['sha256']:
        raise ValueError('FreeType 发布归档 SHA-256 不一致')
    out.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive, 'r:xz') as tar:
        members = tar.getmembers()
        seen = set()
        for m in members:
            p = PurePosixPath(m.name)
            if not p.parts or p.parts[0] != 'freetype-2.15.0' or '..' in p.parts or '\\' in m.name or ':' in m.name or not (m.isfile() or m.isdir()) or p in seen:
                raise ValueError('FreeType 归档包含不安全路径或类型')
            seen.add(p)
        # 逐文件复制，忽略归档权限与链接，兼容 Python 3.10。
        for m in members:
            p = out/m.name
            if m.isdir():
                p.mkdir(parents=True, exist_ok=True)
            else:
                p.parent.mkdir(parents=True, exist_ok=True)
                with tar.extractfile(m) as src, p.open('xb') as dst:
                    shutil.copyfileobj(src, dst)
    source = out/'freetype-2.15.0'
    if extract_only:
        return source
    build = out/'build'
    # 当前只处理普通 OTF/TTF/TTC 单色字形，不额外引入压缩及排版依赖。
    command = ['cmake','-S',str(source),'-B',str(build),'-G','Ninja',
               '-DCMAKE_BUILD_TYPE=Release','-DBUILD_SHARED_LIBS=OFF',
               *['-DFT_DISABLE_'+x+'=ON' for x in ('ZLIB','BZIP2','PNG','HARFBUZZ','BROTLI')]]
    for name, cmd in [('configure',command),('compile',['cmake','--build',str(build),'--parallel',str(jobs)])]:
        with (out/(name+'.log')).open('wb') as log:
            subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT,check=True)
    return [source/'include',build/'include'], build/'libfreetype.a'
