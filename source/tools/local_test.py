# SPDX-License-Identifier: GPL-3.0-only
"""在 Windows 或 Linux x64 本地构建及运行桌面测试版。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import venv

from analyze import PE, SAMPLE_DIGESTS, SAMPLE_FILENAMES, sample_build_dir
from asset_boot import stage_assets
from pipeline import ROOT
from build_resources import auto_jobs, install_wheels
from build_layout import build_state, player_build

TOOLS = Path(__file__).resolve().parent
LOCAL = ROOT / '.local'

WINDOWS = sys.platform == 'win32'
PROGRAM = 'FongYungRecomp.exe' if WINDOWS else 'boot_probe'

def digest(path):
    # 分块计算，既校验本地构建产物，也校验原始样本副本。
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()

def check_platform():
    # 精简环境可能无法查询处理器名称，改用 Python 本身的编译平台确认架构。
    import sysconfig
    machine = platform.machine().lower() or sysconfig.get_platform().split('-')[-1].lower()
    if sys.platform not in ('linux','win32') or sys.maxsize < 2**32 or machine not in ('x86_64','amd64'):
        raise ValueError('需要 Windows 或 Linux x86-64 及 64 位 Python。')
    if sys.version_info < (3, 10):
        raise ValueError('需要 Python 3.10 或以上版本。')

def import_player_assets(source, assets):
    # 只有原来没有游戏资产时才从玩家选择的游戏目录准备运行资源。
    if (assets / "resource/msoul.res").is_file():
        return
    if assets.exists() and any(assets.iterdir()):
        raise ValueError("assets 已有内容但缺少原版资源，请补齐后重试。")
    if not (source / "resource/msoul.res").is_file() or source.resolve() == assets.resolve():
        raise ValueError("请从完整游戏目录选择 EXE，或先准备好 assets。")
    import tempfile
    directories = ("battlescene", "camera", "creature", "data", "extra", "image", "music",
                   "resource", "scenes", "sgame", "texture", "waves")
    print("准备本地运行资源："+str(assets),flush=True)
    with tempfile.TemporaryDirectory(dir=assets.parent, prefix=".assets-") as scratch:
        pending = Path(scratch) / "assets"
        pending.mkdir()
        for name in directories:
            if (source / name).is_dir():
                shutil.copytree(source / name, pending / name)
        for name in ("environment.dat", "fongyung.ini"):
            if (source / name).is_file():
                shutil.copyfile(source / name, pending / name)
        (pending / "save").mkdir()
        if assets.exists():
            assets.rmdir()
        pending.rename(assets)


def build(args):
    # 先校验用户资产和原版 EXE，避免耗时编译后才发现样本不匹配。
    public = player_build(ROOT)
    # 玩家默认构建精简程序，开发目录默认保留可定位到源码的调试信息。
    if args.variant is None:
        if args.optimization:
            args.variant='debug' if args.optimization=='0' else 'release'
        else:
            args.variant='release' if public else 'debug'
    print('构建类型：'+args.variant,flush=True)
    if public and not WINDOWS:
        raise ValueError('玩家构建入口需要 Windows x64。')
    selected = os.environ.get("FY_SELECTED_GAME_EXE") if public else None
    if public and args.assets.absolute() != ROOT.parent / 'assets':
        raise ValueError('玩家构建必须使用与 .build 同级的 assets。')
    if selected:
        import_player_assets(Path(selected).resolve(strict=True).parent, args.assets)
    assets = args.assets.resolve(strict=True)
    exe = (build_state(ROOT) / 'input/FongYung.exe' if selected else
           args.exe or assets / 'FongYung.exe').resolve(strict=True)
    if not assets.is_dir() or LOCAL.resolve().is_relative_to(assets):
        raise ValueError('请指定独立的原始游戏目录。')
    sample = next((k for k,v in SAMPLE_DIGESTS.items() if v == digest(exe)), None)
    if not sample:
        raise ValueError('EXE SHA-256 不属于已确认的两个样本。')
    PE(exe, sample)
    # 默认只使用已经存在的系统繁中字体，不下载或分发字体。
    font_path = args.font
    if font_path is None and WINDOWS:
        fonts = Path(os.environ.get('WINDIR',r'C:\Windows'))/'Fonts'
        font_path = next((fonts/n for n in ('mingliu.ttc','msjh.ttc','msyh.ttc') if (fonts/n).is_file()),None)
    if font_path is None:
        raise ValueError('没有找到繁中字体，请通过 --font 指定。')
    font = font_path.resolve(strict=True)
    if not font.is_file():
        raise ValueError('请指定有效的繁体中文字体文件。')
    latin = args.latin.resolve(strict=True) if args.latin else None
    if latin and not latin.is_file():
        raise ValueError('拉丁字体必须是文件。')
    if WINDOWS:
        # 上游使用窄字符文件 API；首次 Windows 测试暂限制实际宿主路径为 ASCII。
        # 原版资源内部路径的 CP950/Unicode 适配另行验证，不宣称已解决。
        for path in (ROOT,assets,exe,font,latin):
            if path is not None and not str(path).isascii():
                raise ValueError('Windows 首测请使用纯 ASCII 路径：'+str(path))
        from windows_build import compiler_pair
        compiler_pair(args.cc)
    for name in (args.cc, 'cmake', 'ninja', *(() if WINDOWS else ('pkg-config',))):
        if not shutil.which(name):
            raise ValueError('缺少构建工具：'+name)
    if not WINDOWS and subprocess.run(['pkg-config','--exists','x11','xext']).returncode:
        raise ValueError('缺少 X11/Xext 开发库，请参考构建说明。')
    target = LOCAL / sample
    # 不覆盖此前的本地资产、存档或运行日志，避免构建工具删除玩家数据。
    # 日常重复构建只更新已有同样本目录中的程序和报告，保留玩家存档与配置。
    reuse = WINDOWS and not public and target.is_dir() and not args.include_saves and (target/'local.json').is_file()
    if reuse:
        saved=json.loads((target/'local.json').read_text(encoding='utf-8'))
        reuse=saved.get('sample')==sample and (target/'assets').is_dir() and target.resolve()==LOCAL.resolve()/sample
    if not public and target.exists() and not reuse:
        raise ValueError('本地测试目录已存在；请先备份并移走 '+str(target))
    env = dict(os.environ, FY_FONT_CJK=str(font), FY_FONT_CJK_FACE=str(args.face))
    if latin:
        env['FY_FONT_LATIN'] = str(latin)
    else:
        env.pop('FY_FONT_LATIN', None)
    # 每次构建创建新的隔离环境，由官方 PyPI 获取与本机平台匹配的固定版本 wheel。
    state = build_state(ROOT)
    vdir = state / 'local_venv'
    if vdir.resolve() != state.resolve() / vdir.name:
        raise ValueError('虚拟环境必须位于构建工作目录内。')
    if vdir.exists():
        shutil.rmtree(vdir)
    vdir.parent.mkdir(parents=True, exist_ok=True)
    venv.EnvBuilder(with_pip=True).create(vdir)
    py = vdir / ('Scripts/python.exe' if WINDOWS else 'bin/python')
    install_wheels(py,state / 'downloads' / 'wheels')
    # 并发在实际编译前根据可用物理内存决定；显式 --jobs 优先。
    if args.jobs is None:
        args.jobs=auto_jobs()
    print(f'编译并发：{args.jobs}',flush=True)
    if public: print('[progress] 36',flush=True)
    cmd = [str(py),str(TOOLS/'boot_probe.py'),str(exe),'--sample',sample,'--desktop',
           '--build-only','--cc',args.cc,'--jobs',str(args.jobs),'--variant',args.variant]
    subprocess.run(cmd,env=env,check=True)
    compiled = sample_build_dir(ROOT,sample)
    report = json.loads((compiled/'report.json').read_text(encoding='utf-8'))
    program = compiled/PROGRAM
    if report.get('platform')!=sys.platform or not report.get('linked') or not report.get('desktop') or report.get('sample_sha256') != SAMPLE_DIGESTS[sample] or report.get('program_sha256') != digest(program):
        raise ValueError('构建报告与实际程序不匹配。')
    if public:
        import tempfile
        destination = ROOT.parent / PROGRAM
        # 先在同一目录校验临时副本，再一次性替换。构建失败时保留已有 EXE。
        with tempfile.NamedTemporaryFile(dir=destination.parent, prefix='.recomp-', delete=False) as stream:
            pending = Path(stream.name)
        try:
            shutil.copyfile(program,pending)
            if digest(pending) != report['program_sha256']:
                raise ValueError('待安装程序校验失败。')
            pending.replace(destination)
        finally:
            pending.unlink(missing_ok=True)
        # 游戏 EXE 已完成校验和替换，构建器可以结束本次升级状态。
        (ROOT/'source'/'upgrade.pending').unlink(missing_ok=True)
        print('[progress] 100',flush=True)
        print('构建完成：'+str(destination),flush=True)
        return 0
    # 只在构建成功后创建可运行目录；失败时保留日志，不声称游戏已验收。
    LOCAL.mkdir(parents=True,exist_ok=True)
    import tempfile
    temporary = Path(tempfile.mkdtemp(prefix='.staging-',dir=LOCAL))
    try:
        shutil.copy2(program,temporary/PROGRAM)
        shutil.copy2(compiled/'report.json',temporary/'report.json')
        if reuse:
            # 游戏正在运行时 Windows 会拒绝替换，此时旧程序和旧报告都保留。
            backup=temporary/'previous.exe'
            if (target/PROGRAM).is_file():
                shutil.copy2(target/PROGRAM,backup)
            (temporary/PROGRAM).replace(target/PROGRAM)
            try:
                (temporary/'report.json').replace(target/'report.json')
            except OSError:
                if backup.exists():
                    backup.replace(target/PROGRAM)
                else:
                    (target/PROGRAM).unlink()
                raise
            backup.unlink(missing_ok=True)
            temporary.rmdir()
        else:
            entries = stage_assets(assets,temporary/'assets',args.include_saves)
            (temporary/'assets'/'save').mkdir(exist_ok=True)
            # Linux 诊断程序仍从文件加载样本。Windows 宿主已链接初始化数据。
            if not WINDOWS:
                shutil.copy2(exe,temporary/SAMPLE_FILENAMES[sample])
                if digest(temporary/SAMPLE_FILENAMES[sample]) != SAMPLE_DIGESTS[sample]:
                    raise ValueError('原版样本复制校验失败。')
            (temporary/'logs').mkdir()
            # 记录字体外部路径，避免重新分发字体；移动电脑后可通过 --font 修改。
            config={'sample':sample,'font':str(font),'face':args.face,'latin':str(latin) if latin else None,'asset_count':len(entries)}
            (temporary/'local.json').write_text(json.dumps(config,ensure_ascii=False,indent=2),encoding='utf-8')
            (temporary/'asset_manifest.json').write_text(json.dumps(entries,ensure_ascii=False,indent=2),encoding='utf-8')
            if target.exists():
                raise ValueError('目标目录已存在。')
            temporary.rename(target)
    except BaseException:
        shutil.rmtree(temporary,ignore_errors=True)
        raise
    if WINDOWS:
        # 物理机只需复制程序。游戏副本、诊断报告及存档留在本地测试目录。
        release=ROOT/'release'
        release.mkdir(exist_ok=True)
        from build_package import export_package
        package = release/'FongYungRecomp-build-kit-win-x64.zip'
        count = export_package(package)
        shutil.copy2(program,release/PROGRAM)
        if args.variant=='profile':
            shutil.copy2(compiled/'windows/bin/FongYungRecomp.debug',release/'FongYungRecomp.debug')
        else:
            # 其他模式不能沿用不同程序的同名符号。
            (release/'FongYungRecomp.debug').unlink(missing_ok=True)
        print(f'分发构建包已生成：{package}（{count} 个文件）',flush=True)
    print('本地构建和资产组装完成：'+str(target))
    print('下一步：python "'+str(TOOLS.parent/'build.py')+'" run --sample '+sample)
    return 0

def run(args):
    # 使用独立资产副本运行，原始游戏路径不进入 Guest 可写目录。
    target=LOCAL/args.sample
    config=json.loads((target/'local.json').read_text(encoding='utf-8'))
    report=json.loads((target/'report.json').read_text(encoding='utf-8'))
    exe=target/SAMPLE_FILENAMES[args.sample]
    program=target/PROGRAM
    if report.get('platform')!=sys.platform or config['sample']!=args.sample or not report.get('linked') or not report.get('desktop') or report.get('sample_sha256')!=SAMPLE_DIGESTS[args.sample] or (not WINDOWS and digest(exe)!=SAMPLE_DIGESTS[args.sample]) or report.get('program_sha256')!=digest(program):
        raise ValueError('本地程序、原始样本或构建报告不匹配。')
    if not WINDOWS and not (os.environ.get('DISPLAY') or os.environ.get('WAYLAND_DISPLAY')):
        raise ValueError('未发现桌面会话，请在实际 Linux 桌面运行。')
    font=Path(args.font or config['font']).resolve(strict=True)
    latin=Path(config['latin']).resolve(strict=True) if config['latin'] else None
    env=dict(os.environ,FY_FONT_CJK=str(font),FY_FONT_CJK_FACE=str(args.face if args.face is not None else config['face']),FY_HLE_TRACE='1' if args.trace else '0')
    if latin:
        env['FY_FONT_LATIN']=str(latin)
    else:
        env.pop('FY_FONT_LATIN',None)
    # 默认禁止自动菜单操作、逐笔回读和捕获；所有诊断必须明确开启。
    for name in ('FY_TEST_MENU_CLICK','FY_CAPTURE_FIRST_FRAME','FY_CAPTURE_SCENE_FLIP','FY_CAPTURE_SCENE_FRONT','FY_CAPTURE_3D','FY_CAPTURE_SCENE_DRAWS','FY_TRACE_SCENE_CLIP','FY_TRACE_SCENE_INPUTS'):
        env.pop(name,None)
    import tempfile
    logdir=Path(tempfile.mkdtemp(prefix='run-',dir=target/'logs'))
    if args.capture:
        env['FY_CAPTURE_SCENE_FLIP']=str(args.capture)
        env['FY_CAPTURE_SCENE_FRONT']=str(logdir/'scene.ppm')
    # 无强制超时，允许实际游戏操作；退出码按原样保留，不认定为成功。
    print('运行日志：'+str(logdir/'boot.log'),flush=True)
    if not WINDOWS:
        import resource
        resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    with (logdir/'boot.log').open('wb') as log:
        rc=subprocess.run([str(program),'--desktop-boot','-' if WINDOWS else str(exe)],cwd=target/'assets',
                          env=env,stdout=log,stderr=subprocess.STDOUT).returncode
    (logdir/'exit.json').write_text(json.dumps({'exit_code':rc},indent=2),encoding='utf-8')
    print('运行结束，退出码：'+str(rc))
    return rc if rc>=0 else 128-rc

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest='mode',required=True)
    b=sub.add_parser('build',help='下载固定依赖、构建并复制原始资产')
    b.add_argument('assets',type=Path)
    b.add_argument('--exe',type=Path)
    b.add_argument('--font',type=Path)
    b.add_argument('--latin',type=Path)
    b.add_argument('--face',type=int,default=0)
    b.add_argument('--cc',default='clang' if WINDOWS else 'gcc')
    b.add_argument('--jobs',type=int,choices=range(1,9),default=None,help='默认按 CPU 与可用内存自动选择 1 至 8 路')
    options=b.add_mutually_exclusive_group()
    options.add_argument('--optimization',choices=('0','2'),help='兼容原有命令行，手动指定优化等级')
    options.add_argument('--variant',choices=('release','debug','profile'),help='正式、调试或性能分析构建')
    b.add_argument('--include-saves',action='store_true')
    r=sub.add_parser('run',help='在真实桌面运行已组装版本')
    r.add_argument('--sample',choices=tuple(SAMPLE_DIGESTS),default='provided')
    r.add_argument('--font',type=Path)
    r.add_argument('--face',type=int)
    r.add_argument('--trace',action='store_true')
    r.add_argument('--capture',type=int,metavar='帧号')
    args=parser.parse_args()
    if args.mode=='run' and args.capture is not None and not 1<=args.capture<=999999:
        parser.error('捕获帧号必须在 1 至 999999 之间。')
    try:
        check_platform()
        return build(args) if args.mode=='build' else run(args)
    except (OSError,ValueError,RuntimeError,subprocess.CalledProcessError) as e:
        print('失败：'+str(e),file=sys.stderr)
        return 1

if __name__=='__main__':
    raise SystemExit(main())
