# SPDX-License-Identifier: GPL-3.0-only
"""使用上游 Windows HLE 及统一 CMake 工程构建 Windows x64 PE。"""
import json
from pathlib import Path
import re
import shutil
import subprocess

from pipeline import ROOT, dump
from build_layout import player_build

def compiler_pair(cc):
    # 必须使用 GNU ABI 的 x64 Windows 编译器；clang-cl 和 MSVC 与上游适配不兼容。
    path = shutil.which(cc)
    if not path:
        raise ValueError('找不到编译器：'+cc)
    machine = subprocess.check_output([path, '-dumpmachine'], text=True).strip().lower()
    if not machine.startswith(('x86_64','amd64')) or not any(x in machine for x in ('mingw','windows-gnu')):
        raise ValueError('需要 MinGW-w64 x64 GNU ABI 编译器，实际目标：'+machine)
    compiler = Path(path)
    stem = compiler.stem
    if stem.endswith('clang'):
        cxx_name = stem + '++'
    elif stem.endswith('gcc'):
        cxx_name = stem[:-3] + 'g++'
    else:
        raise ValueError('请明确选择 clang 或 gcc')
    cxx = shutil.which(str(compiler.with_name(cxx_name+compiler.suffix))) or shutil.which(cxx_name)
    if not cxx:
        raise ValueError('找不到配套 C++ 编译器：'+cxx_name)
    cxx_machine = subprocess.check_output([cxx, '-dumpmachine'], text=True).strip().lower()
    if cxx_machine != machine:
        raise ValueError('C/C++ 编译器目标不一致')
    return path, cxx, machine

def cmake_quote(path):
    # CMake 括号参数不会解释空格、反斜杠或美元符号；拒绝可终止括号的特殊路径。
    value = Path(path).resolve().as_posix()
    if ']==]' in value or '\n' in value:
        raise ValueError('不支持的构建路径：'+value)
    return '[==['+value+']==]'

def build_windows(out, sources, hle, include, sdl, ft, args, report, manifest):
    from pefile import PE
    from game_icon import extract_icon
    cc, cxx, machine = compiler_pair(args.cc)
    config = Path(__file__).resolve().parents[1]/'config/windows'
    # 强制使用已下载并核验的上游 Windows 适配层，不临时获取另一版本。
    for name in ('posix.c','posix.h','sys/mman.h','sys/statvfs.h'):
        if not (hle/'win'/name).is_file():
            raise ValueError('固定上游缺少 Windows 适配文件：'+name)
    icon = out/'FongYung.ico'
    print('正在提取原版程序图标',flush=True)
    extract_icon(args.exe,icon)
    # 初始化表与生成的游戏代码一起编译，不需要在目标机器上重新解析原版程序。
    from game_data import generate
    data = out/'game_data.c'
    generate(args.exe, out/'strict_generated', data, report['sample_sha256'])
    sources = [*sources, data]
    inputs = out/'windows_sources.cmake'
    inputs.write_text('set(FY_SOURCES\n' + '\n'.join('    '+cmake_quote(x) for x in sources) + '\n)\n', encoding='utf-8')
    build = out/'windows'
    report.update(platform='win32',compiler=cc,compiler_target=machine,units_expected=len(sources)+2,stages=[])
    cmd = ['cmake','-S',str(config),'-B',str(build),'-G','Ninja',
           '-DCMAKE_BUILD_TYPE=Release','-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE',
           '-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE','-DCMAKE_EXPORT_NO_PACKAGE_REGISTRY=TRUE',
           '-DCMAKE_C_COMPILER='+cc,'-DCMAKE_CXX_COMPILER='+cxx,
           '-DFY_HLE='+hle.as_posix(),'-DFY_INCLUDE='+include.as_posix(),'-DFY_SDL='+sdl.as_posix(),
           '-DFY_FT='+ft.as_posix(),'-DFY_INPUTS='+inputs.as_posix(),'-DFY_VARIANT='+args.variant,
           '-DFY_PROVIDED='+str(int(args.sample=='provided'))]
    # 每阶段保存真实退出码及完整标准输出，构建中断也能定位失败。
    for name, command in [('configure',cmd),('compile',['cmake','--build',str(build),'--target','FongYungRecomp','--parallel',str(args.jobs)])]:
        logfile = out/('windows-'+name+'.log')
        print('正在执行 Windows '+name+'；日志：'+str(logfile),flush=True)
        with logfile.open('wb') as log:
            if player_build(ROOT):
                print('[progress] 65' if name=='configure' else '[progress] 70',flush=True)
                with subprocess.Popen(command,stdout=subprocess.PIPE,stderr=subprocess.STDOUT) as process:
                    last_progress = -1
                    for line in process.stdout:
                        log.write(line)
                        match = re.match(rb'^\[(\d+)/(\d+)\]',line)
                        if name=='compile' and match and int(match[2]):
                            progress = min(96,70+26*int(match[1])//int(match[2]))
                            if progress != last_progress:
                                print(f'[progress] {progress}',flush=True)
                                last_progress = progress
                        print(line.decode('utf-8','replace').rstrip(),flush=True)
                    rc = process.wait()
            else:
                rc = subprocess.run(command,stdout=log,stderr=subprocess.STDOUT).returncode
        report['stages'].append({'name':name,'exit_code':rc,'log':logfile.name})
        dump(manifest,report)
        if rc:
            return None
        if name == 'configure':
            # SDL 必须确实生成 Windows 窗口及 Vulkan GPU 配置，不能以参数代替证据。
            headers = list((build/'sdl').rglob('SDL_build_config.h'))
            required = ('SDL_VIDEO_DRIVER_WINDOWS','SDL_VIDEO_VULKAN','SDL_GPU_VULKAN')
            if not any(all(re.search(r'^#define\s+'+macro+r'\s+1\b',p.read_text(encoding='utf-8'),re.M)
                           for macro in required) for p in headers):
                raise ValueError('SDL 配置未确认 Windows 视频和 Vulkan GPU')
    # 只有真正产出的 AMD64 PE32+ 才能进入本地发行目录。
    program = build/'bin/FongYungRecomp.exe'
    if not program.is_file():
        raise ValueError('构建未产生 Windows 游戏程序')
    # 资源在链接时加入，避免事后更新 PE 截断调试符号。回读校验实际图标。
    check_icon = out/'verified.ico'
    extract_icon(program,check_icon)
    if check_icon.read_bytes()!=icon.read_bytes():
        raise ValueError('链接后的图标与原版图标不一致')
    image = PE(str(program),fast_load=True)
    try:
        if image.FILE_HEADER.Machine!=0x8664 or image.OPTIONAL_HEADER.Magic!=0x20b:
            raise ValueError('输出不是 Windows AMD64 PE32+')
        image.parse_data_directories()
        imports = sorted({row.dll.decode('ascii',errors='replace') for row in getattr(image,'DIRECTORY_ENTRY_IMPORT',[])})
        report['host_imports']=imports
        # 如静态工具链仍引入非系统运行库，不能在用户机器上静默缺失。
        forbidden = [x for x in imports if re.match(r'(SDL3|libwinpthread|libgcc|libstdc\+\+|libc\+\+|libunwind|freetype|libfreetype)',x,re.I)]
        if forbidden:
            raise ValueError('输出存在未打包的运行库：'+', '.join(forbidden))
    finally:
        image.close()
    target = out/'FongYungRecomp.exe'
    shutil.copy2(program,target)
    report['linked']=True
    dump(manifest,report)
    return target
