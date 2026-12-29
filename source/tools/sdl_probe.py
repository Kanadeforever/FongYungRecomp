# SPDX-License-Identifier: GPL-3.0-only
"""从固定下载版本 SDL3 原始源码构建独立 Linux 无界面探针。"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
from upstream_source import extract_source


def build_sdl(out, jobs, desktop=False, extract_only=False):
    # 统一从固定源码构建 SDL，调用者提供独立的 .build 子目录。
    out.mkdir(parents=True, exist_ok=True)
    sdl = extract_source('SDL-release-3.4.22', out)
    if extract_only:
        return sdl
    build = out/'build'
    # 无界面诊断保留精简配置；桌面实验显式启用 X11，避免依赖未安装的 Wayland 开发库。
    command = ['cmake', '-S', str(sdl), '-B', str(build), '-G', 'Ninja',
               '-DCMAKE_BUILD_TYPE=Release', '-DSDL_STATIC=ON', '-DSDL_SHARED=OFF',
               '-DSDL_GPU=ON', '-DSDL_VULKAN=ON', '-DSDL_X11='+('ON' if desktop else 'OFF'), '-DSDL_WAYLAND=OFF',
               '-DSDL_UNIX_CONSOLE_BUILD='+('OFF' if desktop else 'ON'), '-DSDL_DUMMYVIDEO=ON', '-DSDL_OFFSCREEN=ON',
               '-DSDL_TESTS=OFF', '-DSDL_TEST_LIBRARY=OFF', '-DSDL_EXAMPLES=OFF']
    for name, cmd in [('configure', command), ('compile', ['cmake', '--build', str(build), '--parallel', str(jobs)])]:
        with (out/(name+'.log')).open('wb') as log:
            subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, check=True)
    if desktop:
        # 请求启用不等于真正启用；检查本次配置生成的头文件，而不是相信 CMake 输入选项。
        headers = list(build.rglob('SDL_build_config.h'))
        if not any('#define SDL_VIDEO_DRIVER_X11 1' in h.read_text(encoding='utf-8') for h in headers):
            raise RuntimeError('SDL 未实际启用 X11，不能发行桌面构建。')
    return sdl/'include', build/'libSDL3.a'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', type=int, default=4)
    parser.add_argument('--width', type=int, default=640)
    parser.add_argument('--height', type=int, default=480)
    args = parser.parse_args()
    if not (1 <= args.width <= 16384 and 1 <= args.height <= 16384):
        parser.error('诊断尺寸须在 1 至 16384 之间。')
    if sys.platform != 'linux' or args.jobs < 1:
        parser.error('本入口仅用于 Linux 无界面验证，需正数并发数。')
    source = Path(__file__).resolve().parents[1]
    out = source.parent / '.build' / 'sdl_probe'
    # 清除旧构建目录后再构建，不使用已安装的 SDL。
    if out.exists():
        shutil.rmtree(out)
    include, library = build_sdl(out, args.jobs)
    exe = out/'sdl_probe'
    subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-I'+str(include),str(source/'src/sdl_probe.c'),str(source/'src/gpu_targets.c'),str(library),'-pthread','-lm','-ldl','-o',str(exe)],check=True)
    # 设备创建失败必须返回非零，不把无界面窗口成功当作真实 GPU 验收。
    with (out/'probe.log').open('wb') as log:
        rc = subprocess.run([str(exe),str(args.width),str(args.height)],stdout=log,stderr=subprocess.STDOUT).returncode
    print((out/'probe.log').read_text(encoding='utf-8',errors='replace'))
    return rc


if __name__ == '__main__':
    sys.exit(main())
