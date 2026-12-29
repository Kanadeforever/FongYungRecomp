# SPDX-License-Identifier: GPL-3.0-only
"""仅在本机组装可移动的 Linux x64 诊断目录，不发行生成的游戏程序。"""
import argparse
from pathlib import Path
import shutil
import struct
import json
from analyze import SAMPLE_DIGESTS, SAMPLE_FILENAMES, sample_build_dir

from pipeline import ROOT

# AppRun 使用 Linux shell，生成时必须采用 LF，否则 SteamOS 无法识别解释器。
# 普通目录和未来只读 AppImage 共用同一入口；所有可写数据均置于外部目录。
LAUNCHER = r'''#!/bin/sh
set -eu
# 以程序自身所在目录为基准，不能依赖 Steam 或终端的当前工作目录。
root=$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0")")" && pwd)
mode=${1:---map}
case "$mode" in
    --map|--boot|--gpu-map|--gpu-boot|--gpu-pad-boot) ;;
    *) echo '用法：AppRun [--map|--boot|--gpu-map|--gpu-boot|--gpu-pad-boot] [原版EXE]' >&2; exit 64 ;;
esac
[ "$#" -le 2 ] || exit 64
# AppImage 内部挂载目录只读；默认使用镜像旁边的可写数据目录。
# 不可写时显式失败，允许指定外部目录，不静默退回用户主目录。
if [ -n "${FY_PORTABLE_HOME:-}" ]; then
    data=$FY_PORTABLE_HOME
elif [ -n "${APPIMAGE:-}" ]; then
    data=${APPIMAGE%.*}.data
else
    data=$root/data
fi
mkdir -p -- "$data"
data=$(CDPATH= cd -- "$data" && pwd)
# 原版样本仍由用户提供，不会被复制或覆盖。相对路径以调用者目录解析。
exe=${2:-$data/assets/@SAMPLE_FILENAME@}
if [ ! -f "$exe" ]; then
    printf '缺少原版样本：%s\n' "$exe" >&2; exit 65
fi
exe=$(readlink -f -- "$exe")
# 只允许当前已确认的二进制样本，未知版本不能进入底层运行时。
actual=$(sha256sum -- "$exe"); actual=${actual%% *}
# GNU sha256sum 在文件名含反斜杠时可能添加前导转义标志。
actual=${actual#\\}
if [ "$actual" != @SAMPLE_SHA256@ ]; then
    echo '原版 EXE SHA-256 不匹配，停止运行。' >&2; exit 65
fi
mkdir -p -- "$data/config" "$data/save" "$data/cache" "$data/logs" "$data/run"
# XDG 变量只影响本进程及子进程；诊断宿主的实际文件访问仍在独立工作目录。
export XDG_CONFIG_HOME="$data/config" XDG_DATA_HOME="$data/save" XDG_CACHE_HOME="$data/cache"
work=$(mktemp -d "$data/run/boot.XXXXXX")
log=$(mktemp "$data/logs/boot.XXXXXX.log")
printf '诊断日志：%s\n' "$log"
cd -- "$work"
ulimit -c 0
# 不启用软件 Vulkan，不修改系统驱动；如需显式软件测试，由调用者设置环境变量。
exec "$root/usr/bin/boot_probe" "$mode" "$exe" >"$log" 2>&1
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sample', choices=tuple(SAMPLE_DIGESTS), default='original')
    parser.add_argument('--program', type=Path, help='本地诊断程序；同目录需有构建报告')
    parser.add_argument('--output', type=Path, default=ROOT/'.build/portable/FongYungProbe.AppDir')
    args = parser.parse_args()
    # 防止误把 Windows 或 32 位程序、旧目录里的其他文件打包为 Linux 诊断入口。
    program = (args.program or sample_build_dir(ROOT, args.sample)/'boot_probe').resolve(strict=True)
    report = json.loads((program.parent/'report.json').read_text(encoding='utf-8'))
    digest = SAMPLE_DIGESTS[args.sample]
    if not report.get('linked') or report.get('sample_sha256') != digest:
        parser.error('构建报告与指定样本不匹配')
    with program.open('rb') as stream:
        header = stream.read(20)
    if len(header) != 20 or header[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', header, 18)[0] != 62:
        parser.error('需要本地生成的 Linux x86-64 ELF 诊断程序。')
    # 不覆盖已有目录，尤其不能删除用户在其中准备的原版数据和存档。
    out = args.output.resolve()
    if out.exists():
        parser.error('输出目录已存在，请指定新目录；不会删除已有便携数据。')
    bin_dir = out/'usr/bin'
    bin_dir.mkdir(parents=True)
    shutil.copy2(program, bin_dir/'boot_probe')
    (bin_dir/'boot_probe').chmod(0o755)
    (out/'AppRun').write_bytes(LAUNCHER.replace('@SAMPLE_SHA256@', digest).replace('@SAMPLE_FILENAME@', SAMPLE_FILENAMES[args.sample]).encode('utf-8'))
    (out/'AppRun').chmod(0o755)
    print(f'已组装本机诊断目录：{out}（不是可玩发行版或实际 AppImage）')


if __name__ == '__main__':
    main()
