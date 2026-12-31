# SPDX-License-Identifier: GPL-3.0-only
"""按固定白名单生成 Windows 玩家构建包。"""
import argparse
import gzip
import hashlib
import json
import os
import re
import subprocess
from pathlib import Path
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile

from build_layout import build_state
from download_support import candidates, download, verify_sha, wheel_candidates
from upstream_source import source_archive

ROOT = Path(__file__).resolve().parents[2]
BUILDER_ICON = "source/tools/PlayerBuilder.ico"
TOOLS = (
    "analyze.py", "asset_boot.py", "audio_port.py", "boot_probe.py",
    "build_layout.py", "build_resources.py", "codec_tables.py",
    "download_support.py", "freetype_build.py", "game_data.py", "game_icon.py", "lift_driver.py",
    "local_test.py", "mmio_port.py", "msys_mirrors.py", "pipeline.py",
    "portable_env.bat", "scene_shader.py", "sdl_probe.py", "setup_toolchain.ps1",
    "PlayerBuilder.cs", "PlayerUpdate.cs", "StartPlayerBuilder.cs", "stage_player_input.ps1",
    "toolchain_probe/CMakeLists.txt", "toolchain_probe/probe.c", "toolchain_probe/probe.cpp",
    "upstream_source.py", "windows_build.py",
)
FILES = (
    BUILDER_ICON,
    "source/build.py", "source/build_all.bat", "source/setup_toolchain.bat",
    "source/config/FongYungRecomp.toml", "source/config/requirements.txt", "source/config/samples.json",
    "source/config/windows/CMakeLists.txt", "source/upstream/sources.json",
    "source/upstream/toolchain.json", "LICENSE", "docs/公开构建说明.md",
    "docs/分发构建包设计.md",
    "docs/第三方许可证/Ninja-1.13.2许可证.txt", "docs/第三方许可证/随包依赖说明.md",
    "docs/第三方许可证/FreeType-FTL许可证.txt",
    *("source/tools/" + name for name in TOOLS),
)
RUNTIME = (
    "audio_test.c", "bitmap_hle.c", "boot_probe.c", "ddraw_probe.c", "dev_menu.c",
    "dev_menu.h", "font_hle.c", "gamepad_hle.c",
    "gpu_scene.c", "gpu_scene.h", "gpu_sprite.c", "gpu_sprite.h", "gpu_targets.c",
    "gpu_targets.h", "ifc_mouse_hle.c", "locale_hle.c", "mixer_hle.c",
    "mmio_test.c", "text_codec.c", "text_codec.h", "windows_start.c",
    "shaders/pack565.comp", "shaders/rgb565.comp", "shaders/rgb565_spv.h",
    "shaders/specular.frag", "shaders/specular.vert", "shaders/specular_spv.h",
)

def bundled_contents():
    # 从已校验的本地缓存准备随包依赖。干净检出通过现有下载入口补齐所需文件。
    upstream = ROOT / "source/upstream"
    cache = build_state(ROOT) / "downloads"
    sources = json.loads((upstream / "sources.json").read_text(encoding="utf-8"))
    tools = json.loads((upstream / "toolchain.json").read_text(encoding="utf-8"))
    archives = {}
    for name, entry in sources.items():
        if entry.get("bundled_gzip"):
            raw = source_archive(name).read_bytes()
            archives["source/upstream/" + entry["bundled_gzip"]] = gzip.compress(raw, mtime=0)
        elif entry.get("bundled"):
            # GitHub ZIP 容器可随下载节点变化，固定内容树验证归档内的相对路径与字节。
            source = source_archive(name)
            archives["source/upstream/bundled/" + source.name] = source.read_bytes()
    for entry in tools["prebuilt_windows"] + tools["wheels"]:
        if not entry.get("bundled"):
            continue
        name = entry["filename"]
        if "project" in entry:
            urls = wheel_candidates(entry, tools["pypi_indexes"])
            target = cache / "wheels" / name
        else:
            urls = candidates(entry["url"], entry.get("mirrors", []), tools.get("github_proxy_fallbacks", []))
            target = cache / "toolchain" / name
        bundled = upstream / "bundled" / name
        local = download(urls, target, verify_sha(entry["sha256"]), bundled=bundled)
        archives["source/upstream/bundled/" + name] = local.read_bytes()
    return archives


def compile_launcher(sources, output, references=()):
    # 用 Windows 自带的 .NET Framework 编译项目自己的启动器。发行包无需安装额外 GUI 框架。
    windows = Path(os.environ.get("SystemRoot", r"C:\Windows"))
    compiler = windows / "Microsoft.NET/Framework64/v4.0.30319/csc.exe"
    if not compiler.is_file():
        raise ValueError("未找到 Windows .NET Framework C# 编译器：" + str(compiler))
    subprocess.run([str(compiler), "/nologo", "/target:winexe", "/platform:x64", "/codepage:65001",
                    "/win32icon:" + str(ROOT / BUILDER_ICON),
                    *("/reference:" + name for name in references),
                    "/out:" + str(output), *(str(ROOT / "source/tools" / name) for name in sources)], check=True)


def export_package(destination):
    files = (*FILES, *("source/src/" + name for name in RUNTIME))
    version = (ROOT / "source/config/build-kit-version.txt").read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", version):
        raise ValueError("构建包版本须使用三段数字，例如 0.1.0")
    # 清单只收录公开源码和说明。原版文件、场景、分析输出和 EXE 都不参与归档。
    for name in files:
        file = ROOT / name
        if not file.is_file() or not file.resolve().is_relative_to(ROOT):
            raise ValueError("公开清单文件缺失或指向工作区外：" + name)
    dependencies = bundled_contents()
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, suffix=".zip", delete=False) as stream:
        stage = Path(stream.name)
    try:
        # 根目录入口直接转交给 .build 下的图形构建器，assets 供玩家放置游戏文件。
        root_entry = "FongYungBuilder.exe"
        builder_entry = ".build/source/FongYungBuilder.exe"
        manifest_entry = ".build/source/build-kit-manifest.json"
        directories = ("assets/", "update/")
        with tempfile.TemporaryDirectory(dir=destination.parent, prefix="builder-") as builder:
            launcher = Path(builder) / "StartPlayerBuilder.exe"
            gui = Path(builder) / "FongYungBuilder.exe"
            compile_launcher(("StartPlayerBuilder.cs", "PlayerUpdate.cs"), launcher,
                             ("System.Windows.Forms.dll", "System.Web.Extensions.dll",
                              "System.IO.Compression.dll", "System.IO.Compression.FileSystem.dll"))
            compile_launcher(("PlayerBuilder.cs",), gui, ("System.Windows.Forms.dll", "System.Drawing.dll",
                                                         "System.Web.Extensions.dll"))
            # 仓库根目录的许可证随包放入玩家文档目录。
            packed = {(".build/docs/项目许可证.txt" if name == "LICENSE" else ".build/" + name):
                      (ROOT / name).read_bytes() for name in files}
            packed.update({".build/" + name: content for name, content in dependencies.items()})
            packed.update({root_entry: launcher.read_bytes(), builder_entry: gui.read_bytes()})
            hashes = {}
            with ZipFile(stage, "w", compression=ZIP_DEFLATED) as archive:
                for name, content in sorted(packed.items()):
                    hashes[name] = hashlib.sha256(content).hexdigest()
                    archive.writestr(name, content)
                archive.writestr(manifest_entry, json.dumps({"format": 1, "version": version, "files": hashes},
                                                           ensure_ascii=False).encode("utf-8"))
                for directory in directories:
                    archive.writestr(directory, b"")
        with ZipFile(stage) as archive:
            if archive.namelist() != [*sorted(packed), manifest_entry, *directories] or archive.testzip():
                raise ValueError("构建包内容校验失败")
        os.replace(stage, destination)
    finally:
        stage.unlink(missing_ok=True)
    return len(packed) + 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=ROOT / "release/FongYungRecomp-build-kit-win-x64.zip")
    args = parser.parse_args()
    print(f"构建包已生成，共 {export_package(args.output)} 个文件：{args.output}")


if __name__ == "__main__":
    main()
