# SPDX-License-Identifier: GPL-3.0-only
"""独立验证 LVERTEX GPU 管线。完整构建固定 SDL，不使用系统 SDL 或历史对象。"""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
from sdl_probe import build_sdl
from scene_shader import prepare_scene_shader


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', type=int, default=4)
    args = parser.parse_args()
    if sys.platform != 'linux' or not 1 <= args.jobs <= 8:
        parser.error('本诊断需要 Linux 环境，并发数 1～8')
    project = Path(__file__).resolve().parents[1]
    out = project.parent / '.build' / 'scene_probe'
    # 只清理本工具自己的输出目录。原版资产及固定下载归档保持原样。
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    include, library = build_sdl(out / 'sdl', args.jobs)
    shaders = include.parent / 'src/render/gpu/shaders'
    derived = out / 'include'
    prepare_scene_shader(shaders, derived / 'fy_scene.vert.spv.h')
    # 独立回归不链接原版游戏或其他 HLE 模块，只使用真实 GPU 公共 API。
    executable = out / 'scene_test'
    command = ['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror',
               *['-I'+str(p) for p in (include, shaders, derived, project/'src')],
               *[str(project/'src'/name) for name in ('scene_test.c','gpu_scene.c','gpu_targets.c')],
               str(library), '-pthread', '-lm', '-ldl', '-o', str(executable)]
    subprocess.run(command, check=True)
    # 不默认启用任何软件 ICD；研究人员可显式设置 VK_DRIVER_FILES。
    with (out/'test.log').open('wb') as log:
        rc = subprocess.run([str(executable)], stdout=log, stderr=subprocess.STDOUT).returncode
    print((out/'test.log').read_text(encoding='utf-8', errors='replace'))
    return rc


if __name__ == '__main__':
    raise SystemExit(main())
