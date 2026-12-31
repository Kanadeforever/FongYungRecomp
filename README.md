# FongYungRecomp

**在 Windows x64 上，用自己的原版游戏文件构建并运行 FongYungRecomp。**

[快速开始](#快速开始) · [构建游戏](#从源码构建游戏) · [制作安装构建包](#从源码制作-windows-安装构建包) · [项目现状](#项目现状)

这是一个独立开发的静态重编译项目。构建器校验原版 EXE，在玩家电脑上分析和转换代码，再将生成的代码与原生宿主编译为 `FongYungRecomp.exe`。宿主使用 SDL3 和 Vulkan 呈现画面，并适配原版输入、音频和繁体中文字形。

> 请自备完整且版本匹配的原版游戏文件。公开仓库提供项目源码、构建工具、依赖和文档。游戏资源、转换生成的代码和游戏 EXE 保存在玩家本机。

## 关于盗版

本项目从诞生之初，目的就是为了解决本游戏在现代系统下的各种兼容性问题，为本游戏的用户在20多年后的今天回顾怀旧提供一个省心的平台。

所以，本项目自始至终反对盗版，并在整个项目的方方面面强调公开、分发项目文件绝不携带游戏文件。

这是本项目的底线。

本项目是民间作品，与昱泉国际、天下出版有限公司无任何关系，也并未获得其授权。

## 发行包目录结构

```text
FongYungRecomp/
├── .build/
│   ├── docs/
│   ├── source/
│   ├── work/
│   └── builder.lock
├── assets/
│   ├── battlescene/
│   ├── camera/
│   ├── creature/
│   ├── data/
│   ├── extra/
│   ├── image/
│   ├── music/          ← 需要自行原盘提取并转换OGG格式
│   ├── resource/
│   ├── save/           ← 游戏存档文件夹
│   ├── scenes/
│   ├── sgame/
│   ├── texture/
│   ├── waves/
│   ├── FongYung.exe
│   ├── ifc22.dll
│   └── license.txt
├── update/
└── FongYungBuilder.exe

```

## 快速开始

需要 Windows 10 或 11 x64、可用的 Vulkan 驱动和繁体中文字体。

1. 从项目的 GitHub Releases 获取 `FongYungRecomp-build-kit-win-x64.zip`，完整解压到英文且无空格的可写目录。
2. 双击根目录的 `FongYungBuilder.exe`，选择位于完整游戏目录里的原版 EXE，然后点击「开始」。也可以先把完整游戏文件放进 `assets`。
3. 构建完成后点击「启动游戏」，或直接运行根目录生成的 `FongYungRecomp.exe`。

下载不便时，可通过「手动准备依赖」选择本地归档。已有安装可把完整的新版 ZIP 放进 `update/`，从根入口打开新版构建器后点击「升级」。 [玩家构建及升级说明](docs/公开构建说明.md)

## 从源码构建游戏

先准备完整的原版游戏目录。在 Windows 仓库根目录执行下列命令，入口会部署开发工具链、核验原版 EXE 并在本机生成代码。

```powershell
.\source\build_all.bat "D:\YourGameFolder\FongYung"
```

开发目录默认生成带调试符号的 debug 程序，玩家构建包默认使用 release 模式。性能分析可指定 `--variant profile`。本地游戏程序生成在 `release/FongYungRecomp.exe`。将它放在准备好的 `assets` 旁即可运行。编译器配置、Linux 诊断及日志路径见 [源码构建说明](source/readme.md)。

## 从源码制作 Windows 安装构建包

在 Windows 上安装 x64 Python 3.10 或更新版本，从仓库根目录运行以下命令即可生成玩家构建包。打包器使用 Windows 自带的 .NET Framework 编译器，从 `.build/downloads` 复用已验证的依赖，缺少的文件会按版本清单下载并校验。玩家在自己电脑上生成游戏。

```powershell
python -B -X utf8 source/tools/build_package.py
```

输出位于 `release/FongYungRecomp-build-kit-win-x64.zip`，包含根目录启动器和图形构建器。两者都使用项目作者制作并授权随包分发的 [构建器图标](source/tools/PlayerBuilder.ico)。

## 开发与反馈

 报告构建或运行问题时，请附上构建包版本、Windows 版本、复现步骤和关键日志片段。原版文件和个人存档请保留在本机。

## 项目现状

项目仍在开发。已对 Windows 桌面启动、读档、场景载入、部分战斗操作和本地构建做过回归。完整流程和不同硬件环境仍在验证。

开发过程中使用 AI 辅助分析、编写代码和整理文档。构建日志、窗口回归和玩家实机反馈分别记录。

## 许可证

项目自有代码采用 [GPL-3.0](LICENSE) 。随包的第三方依赖保留各自许可、版权与适用的 NOTICE。 [第三方依赖说明](docs/第三方许可证/随包依赖说明.md)

## 致谢

- **静态重编译与分析**：感谢 [pcrecomp](https://github.com/sp00nznet/pcrecomp) 和 [x86-recomp-lifter](https://github.com/Plastiquewind/x86-recomp-lifter) 提供可复用的分析及提升工具，以及 [Capstone](https://www.capstone-engine.org/) 和 [pefile](https://github.com/erocarrera/pefile) 提供反汇编与 PE 解析能力。
- **宿主运行时**：感谢 [SDL3](https://www.libsdl.org/) 提供窗口、GPU 和输入支持，[FreeType](https://freetype.org/) 提供字形栅格化，[stb_vorbis](https://github.com/nothings/stb) 提供 Vorbis 解码。
- **构建工具链**：感谢 [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw)、[CMake](https://cmake.org/)、[Ninja](https://ninja-build.org/)、[Python Build Standalone](https://github.com/astral-sh/python-build-standalone) 和 [MSYS2](https://www.msys2.org/) 的维护者。
