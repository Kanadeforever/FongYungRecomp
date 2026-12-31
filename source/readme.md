# FongYungRecomp 源码构建说明

## Windows x64

玩家运行方法见[公开构建说明](../docs/公开构建说明.md)。以下命令从项目根目录执行。构建需要原版 EXE，编译完成后可从游戏目录运行生成的 Windows 程序。

从源码构建时，可以显式传入自备游戏目录，也可以使用仓库根目录下的默认位置 `.archive/FongYung/`。公开仓库首次构建时会根据已核验的原版样本在本机生成函数目录。Windows 开发构建同时生成本地测试 EXE 和公开构建 ZIP。仅生成玩家 ZIP 时可运行 `python -B -X utf8 source/tools/build_package.py`。打包时按清单下载缺失的随包文件，并将已校验的归档存入 `.build/downloads`。完整解压后双击根目录的 `FongYungBuilder.exe` 即可启动图形构建器。

使用便携工具链时，项目放在英文无空格路径，准备原始游戏目录、网络及足够磁盘空间。Windows 10/11 需要 PowerShell 5.1、tar.exe、curl.exe。可先运行 `source\setup_toolchain.bat`，也可直接调用下列入口自动部署 Python、MSYS2 CLANG64、CMake 和 Ninja。玩家 ZIP 的便携构建步骤见[公开构建说明](../docs/公开构建说明.md)。

```bat
source\build_all.bat "D:\Games\FongYung"
```

本机已有 64 位 Python 3.10 以上、MinGW-w64 x64 GCC/G++、CMake 和 Ninja 时，在能找到这些程序的终端运行以下命令。必须使用 GNU ABI。首次构建下载并校验依赖，Windows 开发目录默认生成调试版，玩家构建包默认生成正式版。

```bat
python -X utf8 source/build.py build "D:\Games\FongYung" --cc gcc
```

默认使用游戏目录下的 FongYung.exe，可用 `--exe` 指定匹配的构建样本，`--font` 指定繁中字体，`--jobs 4` 指定并发数。默认不导入已有存档。Windows 重复构建时，如果 .local 下已有同一样本的有效测试目录，默认仅更新程序和报告。需要重新导入资产或存档时先备份并移走该目录。

音轨解码器的固定上游源码随包提供，解压并校验哈希后放入构建目录。目标机器不需要解码 DLL。请将 44.1 kHz 双声道 Vorbis 放在 assets/music/Track02.ogg 至 Track29.ogg，保留光盘编号，不要从 01 重新编号。音轨和对白测试见 tools/使用说明.md。

## Windows 三种构建方式

| 参数 | 编译与符号 | 用途 |
| --- | --- | --- |
| `--variant debug` | O0，内嵌 DWARF 4，保留栈帧 | 开发目录默认值，便于逐行调试 |
| `--variant release` | O2，链接时移除符号 | 玩家构建包默认值，日常游玩 |
| `--variant profile` | O2，内嵌 DWARF 4，保留栈帧 | 按需分析热点，开发目录另存同次构建的 `release/FongYungRecomp.debug` |

在项目根目录执行 `source\build_all.bat` 即可完成日常交付。开发目录的 `release/` 下同时生成调试版 EXE 和玩家 ZIP。ZIP 中的构建器在玩家本机编译正式版。需要指定模式时，游戏路径放在选项之前，以下命令任选一条。

```bat
source\build_all.bat "D:\Games\FongYung" --variant debug
source\build_all.bat "D:\Games\FongYung" --variant release
source\build_all.bat "D:\Games\FongYung" --variant profile
```

使用 Python 入口也可以在 build 命令后追加同样的参数。旧参数 `--optimization 0`、`--optimization 2` 分别对应 debug、release，与 `--variant` 互斥。调试时使用支持 DWARF 的 GDB 或 addr2line，保留该次构建的源码和生成目录。分析版独立符号应与同次 EXE 一起归档。运行参数 `--dev` 只控制开发菜单。

## 产物与回归

- `release/FongYungRecomp.exe` 是物理机测试程序。只复制此文件，放在 assets 文件夹旁。在目标机器直接双击。不要把原版资产或衍生 EXE 提交至仓库。
- `.local/provided/` 或 `.local/original/` 是隔离的开发测试目录，保存资源副本、清单、报告、程序和日志。运行 `source\run_game.bat`，无硬件 Vulkan 的本机可用 `source\run_software.bat` 显式选择 WebView2 自带的 SwiftShader。可追加 `--sample original`、`--trace` 或 `--capture 10`。日志保存在对应样本的 logs 目录。
- Windows 独立测试使用 `FongYungRecomp.exe --map -` 及 `FongYungRecomp.exe --gpu-map -`。在隔离目录设置 FY_FONT_CJK 指向有效字体。末尾的减号选用编译进去的数据，也可改传原版 EXE 路径做对照。
- 编译失败检查 `.build/boot_probe_provided/` 或 `.build/boot_probe/` 中的 windows-configure.log、windows-compile.log 和 report.json。工具链日志在 `.build/logs/toolchain-setup.log`。
- Linux x86-64 保留 `python3 source/build.py build /path/to/FongYung --font /path/to/font.otf` 和 `python3 source/build.py run`，需 X11、Xext 开发库及 pkg-config。Linux 诊断仍使用原版样本。研究脚本见 [工具说明](tools/使用说明.md)。

## 网络不佳时的手工缓存

从以下官方项目发布页面下载对应文件，放到项目 `.build/downloads/toolchain/`，不要放入 upstream：

- MSYS2：`msys2-base-x86_64-20260927.sfx.exe`  
  https://github.com/msys2/msys2-installer/releases/tag/2026-09-27  
  SHA-256：`ad336cccfda47758b5e15cda993fbba421115cb0b126697daef1ee4dfe37209f`
- Python：`cpython-3.12.16+20261211-x86_64-pc-windows-msvc-install_only.tar.gz`  
  https://github.com/astral-sh/python-build-standalone/releases/tag/20261211  
  SHA-256：`f9dad5bbd14035202bf9598e2032ac15d3036b6ab3e1acaaa13d3f9986168b82`

脚本会核对固定哈希后才解包。MSYS2 其余软件包仍需由 pacman 从官方仓库或已列出的镜像下载并验证签名；这不是完全离线发行。MSYS2 基础包和 CPython 版本固定，但 CLANG64 仓库采用滚动更新，实际编译器/工具包版本记录于 `packages.txt`，不同时间搭建不保证逐位可重现。若需真正冻结整个环境，必须另行保存经过验证的完整本地仓库快照，当前未提供。

已准备的目录可以保留供本项目重复构建，不必手动安装至系统。移动项目后重新运行 `setup_toolchain.bat` 进行检查，虚拟环境会在游戏构建中重新创建。若 MSYS2 或 Python 解包不完整，按报错移走对应的 `.build/toolchain/msys64` 或 `python`，然后重试。若包升级失败，查看日志后重跑；不要禁用 pacman 签名验证。


## 网络及编译加速

- MSYS2 基础归档：对官方 GitHub、官方仓库、清华、中科大及其他清单候选并行试读实际归档，按实测速度选择。每个来源独立保存断点，固定 SHA-256 通过才正式入缓存。
- MSYS2 软件包：按实际仓库数据库测速，分别更新项目内 `mirrorlist.mingw` 和 `mirrorlist.msys`，保留多个候选及原始配置。启用 pacman 5 路包下载、签名验证及失败重试。镜像不是版本锁定仓库快照。
- GitHub 源码：对固定提交或标签的候选文件并行采样，再按实测速度下载。FreeType 有 Savannah 备用域和 SourceForge。每个来源保留独立 `.part`，支持 Range 续传、超时回退、损坏缓存隔离以及原始内容树或 SHA-256 校验。
- Python：原始 PyPI 固定 wheel SHA-256 写入清单，Windows 与 Linux x64 使用不同 Capstone wheel，pefile 通用。备用 simple 索引在 `upstream/toolchain.json` 中维护，索引用于寻找同名文件，最终文件必须匹配原始哈希。创建新 venv 后直接从通过校验的 wheel 离线安装。
- Python 便携基础包将官方 GitHub Release 与备用镜像一同纳入选源。GitHub 下载可配置多个 HTTPS 镜像前缀，用英文分号隔开：

  ```bat
  set "FY_GITHUB_MIRROR=https://mirror-one.example;https://mirror-two.example"
  source\build_all.bat "D:\Games\FongYung"
  ```

  请求形式为 `前缀/https://github.com/...`，代理必须支持该形式。自定义地址会和清单中的官方、镜像和转发地址一同测速。所有来源共用固定校验值。也可手工缓存固定归档。

并发策略：预留 2 GiB 可用物理内存，每路编译暂按约 1.5 GiB 估算，按 CPU 逻辑核心数和内存预算取较小值，限制 1～8 路；无法检测可用内存时最多 4 路。显式 `--jobs 1` 至 `--jobs 8` 覆盖自动值。Ninja、上游重编译对象编译及 SDL/FreeType 构建使用现有并发接口。该内存估计不是硬性内存限制；目前不启用 ccache/sccache，也不做同一个文件的多连接分段下载。每次游戏构建仍重新生成并编译，不使用历史对象或静态库。保留已校验下载缓存和已部署工具链可避免重复网络开销。

## 便携性边界与迁移

构建入口在调用进程范围内设置项目专用 PATH、TEMP/TMP/TMPDIR、HOME、USERPROFILE、APPDATA、LOCALAPPDATA、XDG 缓存及 Python 字节码缓存。CMake 禁止使用或导出用户包注册表；不写系统 PATH、不安装全局软件。MSYS2 自身的包数据库、密钥和包缓存位于项目内的 msys64。Windows 系统 API、驱动、系统缓存及某些应用通过系统已知文件夹 API 访问的位置并非都可通过环境变量控制，当前没有实机文件写入跟踪，不承诺完全零系统痕迹。迁移到新的 ASCII 无空格路径后重新执行构建入口，重新创建 venv 和生成目录；工具链会重新自检，迁移尚未实机验收。首次仍需联网（或手工准备所有依赖及已部署工具链），系统自带工具与运行游戏所需 Vulkan 驱动是宿主前提。

本地下载回归可在便携环境搭建后执行：

```bat
.build\toolchain\python\python.exe -B source\tools\test_download_support.py
```

测试使用本地环回 HTTP 服务模拟截断、Range、不可用来源及错误校验。公网可用性以目标网络的实测为准。


## 性能对照

默认显示配置使用 render_scale = "auto"，窗口使用启动时适配后的窗口高度，无边框使用桌面高度。已有配置继续使用所选值。移动设备转译测试可先用 render_scale = 1 固定在 480 像素高，比较相同存档、视角和窗口模式下的结果。

每 120 个三维帧记录原版绘制笔数、三维命令缓冲提交次数、绘制准备和提交耗时、呈现耗时。呈现含交换链等待。加载计时从读档、战斗入口及战斗场景初始化分别计至下一次三维呈现，各项可能重叠。首次和再次进入同一场景应分开记录。
