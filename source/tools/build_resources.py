# SPDX-License-Identifier: GPL-3.0-only
"""按宿主可用资源决定并发，获取锁定的 Python 依赖。"""
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
from download_support import download, verify_sha, wheel_candidates

MANIFEST = Path(__file__).resolve().parents[1]/'upstream/toolchain.json'

def available_memory():
    # Windows 查询实际可用物理内存；Linux 使用 MemAvailable（容器上限另行处理）。
    if sys.platform == 'win32':
        class MemoryStatus(ctypes.Structure):
            _fields_ = [('length',ctypes.c_ulong),('load',ctypes.c_ulong)] + [
                (name,ctypes.c_ulonglong) for name in
                ('total','available','total_page','avail_page','total_virtual','avail_virtual','extended')]
        status=MemoryStatus()
        status.length=ctypes.sizeof(status)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            return status.available
    elif sys.platform=='linux':
        try:
            values=dict(line.split(':',1) for line in Path('/proc/meminfo').read_text().splitlines())
            memory=int(values['MemAvailable'].split()[0])*1024
            limit=Path('/sys/fs/cgroup/memory.max')
            if limit.exists() and limit.read_text().strip()!='max':
                memory=min(memory,max(0,int(limit.read_text())-int(Path('/sys/fs/cgroup/memory.current').read_text())))
            return memory
        except (OSError,ValueError,KeyError):
            pass
    return None

def auto_jobs(cpu=None, memory=None):
    # 当前重编译代码尚未全量验证超过 8 路并行，保留上限。
    cpu=cpu if cpu is not None else (os.cpu_count() or 1)
    memory=memory if memory is not None else available_memory()
    if memory is None:
        return min(4,max(1,cpu))
    gib=1024**3
    # 预留 2 GiB 给系统，每个编译任务估算 1.5 GiB；这是保守估算而非硬限制。
    return max(1,min(8,cpu,int(max(0,memory-2*gib)/(1.5*gib))))

def install_wheels(py, cache):
    # 两项依赖都锁定到官方 PyPI 对应的 wheel 哈希；镜像不参与信任决策。
    manifest=json.loads(MANIFEST.read_text(encoding='utf-8'))
    cache.mkdir(parents=True,exist_ok=True)
    files=[]
    for entry in manifest['wheels']:
        if entry['platform'] not in ('any',sys.platform):
            continue
        path=cache/entry['filename']
        urls=wheel_candidates(entry,manifest['pypi_indexes'])
        bundled = MANIFEST.parent/'bundled'/path.name if entry.get('bundled') else None
        download(urls,path,verify_sha(entry['sha256']),bundled=bundled)
        files.append(str(path))
    if len(files)!=2:
        raise ValueError('没有与当前平台匹配的固定 wheel')
    # 完全离线安装已验证的文件，不让 pip 从额外索引解析依赖。
    pip_env={key:value for key,value in os.environ.items() if not key.upper().startswith('PIP_')}
    pip_env['PIP_CONFIG_FILE']=os.devnull
    subprocess.run([str(py),'-m','pip','install','--no-index','--no-deps',
                    '--no-cache-dir','--disable-pip-version-check',*files],env=pip_env,check=True)
