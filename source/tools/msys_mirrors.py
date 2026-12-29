# SPDX-License-Identifier: GPL-3.0-only
"""仅修改项目内 MSYS2 镜像配置；保留 pacman 包签名校验。"""
import json
from pathlib import Path
import re
import sys
from download_support import rank

def configure(msys,manifest):
    bases=manifest['msys2_repositories']
    for name, suffix, probe in [('mingw','/mingw/$repo/','/mingw/clang64/clang64.db'),
                                 ('msys','/msys/$arch/','/msys/x86_64/msys.db')]:
        urls=[base+probe for base in bases]
        ranked=rank(urls)
        path=msys/'etc/pacman.d'/('mirrorlist.'+name)
        # 保留基础包原始配置供诊断，排序后保留所有候选以允许 pacman 回退。
        backup=path.with_name(path.name+'.fy-original')
        if path.is_file() and not backup.exists():
            backup.write_bytes(path.read_bytes())
        path.write_text('# 按实际测速排序的 HTTPS 镜像\n'+
                        ''.join('Server = '+url[:-len(probe)]+suffix+'\n' for url in ranked),
                        encoding='utf-8',newline='\n')
    path=msys/'etc/pacman.conf'
    config=path.read_text(encoding='utf-8')
    # 并行下载多个软件包，不改变签名配置；只修改 [options] 中的并行下载项。
    if re.search(r'(?m)^\s*#?\s*ParallelDownloads\s*=',config):
        config=re.sub(r'(?m)^[ \t]*#?[ \t]*ParallelDownloads\s*=[^\n]*','ParallelDownloads = 5',config,count=1)
    else:
        config=config.replace('[options]','[options]\nParallelDownloads = 5',1)
    path.write_text(config,encoding='utf-8',newline='\n')

if __name__=='__main__':
    configure(Path(sys.argv[1]),json.loads(Path(sys.argv[2]).read_text(encoding='utf-8')))
