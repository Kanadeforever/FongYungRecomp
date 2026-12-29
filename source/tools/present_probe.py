# SPDX-License-Identifier: GPL-3.0-only
"""从固定 SDL 源码重新构建独立 Vulkan 交换链回归，不加载游戏。"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
from sdl_probe import build_sdl


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', type=int, choices=range(1, 9), default=4)
    parser.add_argument('--desktop', action='store_true', help='使用实际 X11 窗口，需桌面开发库与显示服务器')
    args = parser.parse_args()
    if sys.platform != 'linux':
        parser.error('目前独立构建入口仅支持 Linux')
    project = Path(__file__).resolve().parents[1]
    out = project.parent / '.build' / ('present_desktop' if args.desktop else 'present_headless')
    # 单独清理本探针的构建目录，不读写其他探针产物或游戏资产。
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    include, library = build_sdl(out / 'sdl', args.jobs, desktop=args.desktop)
    exe = out / 'present_test'
    command = ['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror',
               '-I'+str(include), '-I'+str(project/'src'),
               str(project/'src/present_test.c'), str(project/'src/gpu_targets.c'),
               str(library), '-pthread', '-lm', '-ldl', '-o', str(exe)]
    subprocess.run(command, check=True)
    # 不自动选软件 ICD。若测试环境支持，调用者可显式配置 VK_DRIVER_FILES。
    with (out/'test.log').open('wb') as log:
        rc = subprocess.run([str(exe)] + (['--desktop'] if args.desktop else []),
                            stdout=log, stderr=subprocess.STDOUT, timeout=60).returncode
    print((out/'test.log').read_text(encoding='utf-8', errors='replace'))
    return rc


if __name__ == '__main__':
    raise SystemExit(main())
