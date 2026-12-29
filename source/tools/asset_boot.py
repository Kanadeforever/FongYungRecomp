# SPDX-License-Identifier: GPL-3.0-only
"""把用户提供的游戏资产复制到隔离目录，再执行 Linux x64 启动诊断。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile

from analyze import PE, SAMPLE_DIGESTS, sample_build_dir
from pipeline import ROOT


def stage_assets(source, target, include_saves=False):
    """先检查目录树，再独立复制；绝不使用指向原件的符号链接或硬链接。"""
    # Windows 文件名不区分大小写。拒绝同目录的大小写冲突，避免运行时随机选择。
    files = []
    directories = []
    def walk_error(error):
        # 无法读取的目录不能被默默跳过，否则会误判资产已完整复制。
        raise error
    for directory, dirs, names in os.walk(source, followlinks=False, onerror=walk_error):
        base = Path(directory)
        # 原版存档不应影响默认新游戏测试。保留 save 目录本身，按需显式复制已有存档。
        if not include_saves and base.relative_to(source).parts[:1] and base.relative_to(source).parts[0].casefold() == 'save':
            dirs[:] = []
            continue
        seen = set()
        for name in sorted(dirs + names):
            path = base / name
            mode = path.lstat().st_mode
            key = name.casefold()
            if key in seen:
                raise ValueError(f'同目录存在大小写冲突：{path}')
            seen.add(key)
            if stat.S_ISDIR(mode):
                directories.append(path.relative_to(source))
            elif stat.S_ISREG(mode):
                # Windows 测试目录只保留资源，避免误启动或依赖原版程序。
                if os.name == 'nt' and path.suffix.lower() == '.exe':
                    continue
                files.append(path.relative_to(source))
            else:
                raise ValueError(f'不接受符号链接或特殊文件：{path}')
    # 所有文件进入全新目录，原件不作为 Guest 的可写工作目录。
    target.mkdir()
    for relative in directories:
        (target / relative).mkdir(parents=True, exist_ok=True)
    entries = []
    for relative in files:
        original = source / relative
        copied = target / relative
        shutil.copyfile(original, copied)
        # 仅记录本机诊断样本的哈希；不把游戏内容写入研究报告。
        with copied.open('rb') as stream:
            digest = hashlib.file_digest(stream, 'sha256').hexdigest() if hasattr(hashlib, 'file_digest') else sha256_stream(stream)
        entries.append({'path': relative.as_posix(), 'bytes': copied.stat().st_size, 'sha256': digest})
    return entries


def sha256_stream(stream):
    """兼容 Python 3.10，分块读取大型资产，避免一次性占用大量内存。"""
    digest = hashlib.sha256()
    for block in iter(lambda: stream.read(1024 * 1024), b''):
        digest.update(block)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path, help='与固定样本哈希一致的原版 EXE')
    parser.add_argument('assets', type=Path, help='原始游戏资产目录，保持相对路径')
    parser.add_argument('--sample', choices=tuple(SAMPLE_DIGESTS), default='original', help='选择与本地构建一致的样本')
    parser.add_argument('--program', type=Path, help='本地诊断程序；旁边须有对应 report.json')
    parser.add_argument('--mode', choices=('gpu-boot', 'gpu-pad-boot', 'desktop-boot'), default='gpu-boot')
    parser.add_argument('--timeout', type=int, default=30)
    parser.add_argument('--include-saves', action='store_true', help='显式复制原始存档用于存档回归；默认保留空 save 目录')
    args = parser.parse_args()
    exe = args.exe.resolve(strict=True)
    sample = PE(exe, args.sample)  # 校验明确选择的已知样本。
    source = args.assets.resolve(strict=True)
    program = (args.program or sample_build_dir(ROOT, args.sample) / 'boot_probe').resolve(strict=True)
    build_report = json.loads((program.parent / 'report.json').read_text(encoding='utf-8'))
    if not build_report.get('linked') or build_report.get('sample_sha256') != sample.sha256:
        parser.error('构建报告与当前样本不匹配；请重新构建对应样本')
    # 桌面模式必须与包含真实视频后端的构建报告匹配。
    if args.mode == 'desktop-boot' and not build_report.get('desktop'):
        parser.error('桌面模式需要 boot_probe.py --desktop 构建')
    parent = ROOT / '.build/asset_boot'
    # 禁止把输出放进输入树，避免复制过程递归复制自己。
    if not source.is_dir() or parent.resolve().is_relative_to(source) or not 1 <= args.timeout <= 600:
        parser.error('资产必须是独立目录，超时范围 1～600 秒')
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='run-', dir=parent))
    entries = stage_assets(source, run / 'work', args.include_saves)
    # 字体路径以调用者的工作目录解析，再传给隔离进程。
    env = dict(os.environ, HLE_FILETRACE='1')
    for key in ('FY_FONT_CJK', 'FY_FONT_LATIN'):
        if env.get(key):
            env[key] = str(Path(env[key]).resolve(strict=True))
    report = {'mode': args.mode, 'sample': args.sample, 'sample_sha256': sample.sha256, 'asset_count': len(entries), 'include_saves': args.include_saves, 'assets': entries, 'exit': None}
    print(f'已复制 {len(entries)} 个文件，诊断目录：{run}', flush=True)
    with (run / 'boot.log').open('wb') as log:
        try:
            rc = subprocess.run([str(program), '--' + args.mode, str(exe)], cwd=run / 'work',
                                env=env, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            rc = 'timeout'
    report['exit'] = rc
    (run / 'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(f'诊断退出：{rc}；日志：{run / "boot.log"}', flush=True)
    # 不把原版启动异常、超时或已知断点视为可玩验收。
    return 0 if rc == 0 else 2


if __name__ == '__main__':
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    raise SystemExit(main())
