# SPDX-License-Identifier: GPL-3.0-only
"""从固定目录重新生成并构建 x64 静态重编译启动探针。"""
import argparse
import concurrent.futures
import json
import hashlib
import shlex
from pathlib import Path
import re
import shutil
import subprocess
import sys

from pipeline import ROOT, TOOLS, unpack, dump
from analyze import PE, SAMPLE_DIGESTS, sample_build_dir
from codec_tables import generate_tables
from sdl_probe import build_sdl
from freetype_build import build_freetype
from build_layout import player_build
import os


def apply_save_guard(directory, sources):
    # 在正常读档入口校验 .sav，再复用同一个函数的退出和栈清理代码。
    names = []
    menus = []
    for name in sources:
        path = directory / name
        text = path.read_text(encoding="utf-8")
        if "L_004A3B95:" in text:
            names.append(path)
        if "0x0047F043: mov eax, dword ptr [esi + 0x178]" in text:
            menus.append(path)
    if len(names) != 1 or len(menus) != 1:
        raise ValueError("无法定位唯一的存档保护入口")
    path = names[0]
    text = path.read_text(encoding="utf-8")
    leave = "    ecx = MEM32(esp + 0x4); /* 0x004A3C08: mov ecx, dword ptr [esp + 4] */"
    site = "L_004A3B95:\n"
    if text.count(leave) != 1 or text.count(site) != 1 or "0x004A3BE8: mov eax, dword ptr [esp + 0x18]" not in text:
        raise ValueError("存档保护的槽号或退出地址与原版不一致")
    guarded = site + ("    { extern int fy_validate_save_slot(uint32_t slot); "
                      "if (!fy_validate_save_slot(MEM32(esp+0x18))) goto L_FY_SAVE_REJECT; }\n")
    text = text.replace(site, guarded).replace(leave, "L_FY_SAVE_REJECT:\n"+leave)
    path.write_text(text, encoding="utf-8")

    # 菜单发出读档消息后就准备结束界面。先在确认回调中拦住坏档，保留列表和画面。
    path = menus[0]
    text = path.read_text(encoding="utf-8")
    menu = "    eax = MEM32(esi + 0x178); /* 0x0047F043: mov eax, dword ptr [esi + 0x178] */"
    if text.count(menu) != 1 or "L_0047F09D:" not in text or "0x0047F05A: push 0x142902" not in text:
        raise ValueError("存档界面的确认回调与原版不一致")
    check = ("    { extern int fy_validate_save_slot(uint32_t slot); uint32_t model=MEM32(esi+0x178); "
             "if (!fy_validate_save_slot(MEM32(model+0x68)-MEM32(model+0x6C0)-1)) goto L_0047F09D; }\n")
    path.write_text(text.replace(menu,check+menu), encoding="utf-8")


def apply_scene_far_clip(directory, sources):
    # 只放宽 004175FA 的场景绘制检查。另一个调用点继续使用完整的六面剔除。
    caller = "    RECOMP_CALL(sub_004B0080); /* 0x004175FA: call 0x4b0080 */"
    far_test = "L_004B075A:\n    /* test ecx, ecx */ /* 0x004B075A: test ecx, ecx */"
    edits = (
        (caller, "    { extern int fy_scene_ignore_far_plane; extern int fy_scene_prepare_bounds(unsigned transform);\n"
                 "      fy_scene_ignore_far_plane = fy_scene_prepare_bounds(MEM32(esp+4));\n"
                 + caller + "\n      fy_scene_ignore_far_plane = 0; }"),
        # ECX 是满足 z < w 的包围盒角点数。视作八点均通过，保持其余五面的结果。
        (far_test, far_test.replace("L_004B075A:\n",
            "L_004B075A:\n    { extern int fy_scene_ignore_far_plane; if (fy_scene_ignore_far_plane) ecx = 8; }\n")),
    )
    for site, replacement in edits:
        paths = [directory / name for name in sources]
        matches = [(path, data) for path in paths
                   if site in (data := path.read_text(encoding="utf-8"))]
        if len(matches) != 1 or matches[0][1].count(site) != 1:
            raise ValueError("场景远面剔除补丁位置与原版不一致")
        path, data = matches[0]
        path.write_text(data.replace(site, replacement), encoding="utf-8")


def apply_exploration_movement(directory, sources):
    # 只改探索定时更新中的两个前进键读取及原地转向。菜单和战斗消息仍走原来的回调。
    sites = (
        ("    SET_LO8(eax, MEM8(0x4E74C0)); /* 0x004A3886: mov al, byte ptr [0x4e74c0] */",
         "    fy_move=fy_exploration_move(edi);\n"
         "    SET_LO8(eax, fy_move<0?MEM8(0x4E74C0):fy_move);"),
        ("    SET_LO8(eax, MEM8(0x4E74B4)); /* 0x004A38AE: mov al, byte ptr [0x4e74b4] */",
         "    SET_LO8(eax, fy_move<0?MEM8(0x4E74B4):0);"),
        ("    SET_LO8(eax, MEM8(0x4E74C0)); /* 0x004A38F8: mov al, byte ptr [0x4e74c0] */",
         "    SET_LO8(eax, fy_move<0?MEM8(0x4E74C0):fy_move);"),
    )
    for name in sources:
        path = directory / name
        data = path.read_text(encoding="utf-8")
        if data.count(sites[0][0]) != 1:
            continue
        data = "extern int fy_exploration_move(unsigned actor);\n" + data
        # 入口别名有自己的跳转表。把临时状态放入函数开头供各入口共享。
        entry = "    RECOMP_ENTER(0x004A3800u);"
        if data.count(entry) != 1 or any(data.count(site) != 1 for site, _ in sites):
            raise ValueError("探索移动补丁地址与原版不一致")
        data = data.replace(entry, "    int fy_move=-1;\n"+entry)
        for site, replacement in sites:
            data = data.replace(site, replacement)
        path.write_text(data,encoding="utf-8")
        return
    raise ValueError("无法定位探索移动更新")


def apply_exploration_camera(directory, sources):
    # 原版在提交模型前已合并世界矩阵与观察矩阵，从场景入口取得仍独立的观察矩阵。
    # 更新默认跟随镜头时，键盘转向期间保留镜头朝向，只跟随角色位置。
    view = "    RECOMP_CALL(sub_004106A0); /* 0x004161F4: call 0x4106a0 */"
    aim = "    RECOMP_CALL(sub_004A50D0); /* 0x004AA3C8: call 0x4a50d0 */"
    edits = {
        view: view + ("\n    { extern void fy_exploration_view(unsigned matrix); "
                      "fy_exploration_view(MEM32(esp+4)); }"),
        aim: ("    { extern void fy_exploration_follow_aim(unsigned game,unsigned direction); "
              "fy_exploration_follow_aim(esi,MEM32(esp+4)); }\n") + aim,
    }
    for name in sources:
        path = directory / name
        text = path.read_text(encoding="utf-8")
        for site in tuple(edits):
            if text.count(site) == 1:
                text = text.replace(site,edits.pop(site))
                path.write_text(text,encoding="utf-8")
    if edits:
        raise ValueError("无法定位探索镜头的观察矩阵或跟随入口")


def apply_render_clock(directory, sources):
    # 原版按槽轮询。仅接管已启用的绘制回调，逻辑、音轨和剧情仍走原计时器。
    site = "L_0042A92D:\n"
    for name in sources:
        path = directory / name
        text = path.read_text(encoding="utf-8")
        if text.count(site) != 1:
            continue
        if not all(label in text for label in ("L_0042A952:", "L_0042A958:", "0x0042A953: call edi")):
            raise ValueError("绘制分派位置不匹配")
        text = text.replace(site, site + """    if (edi == 0x004A3930u) {
        extern int fy_render_due(void);
        int due = fy_render_due();
        if (due == 0) goto L_0042A958;
        if (due > 0) goto L_0042A952;
    }
""")
        path.write_text(text, encoding="utf-8")
        return
    raise ValueError("无法定位原版绘制计时器")


def apply_random_encounter_switch(directory, sources):
    # 只跳过由探索移动触发的随机判定。事件动作和开发菜单仍可调用 004AABF0。
    site = "    RECOMP_CALL(sub_004AAA10); /* 0x004AA3DE: call 0x4aaa10 */"
    for name in sources:
        path = directory / name
        text = path.read_text(encoding="utf-8")
        if text.count(site) == 1:
            text = text.replace(site, "    { extern int fy_random_encounters_enabled(void);\n"
                "      if (fy_random_encounters_enabled()) {\n"+site+"\n"
                "      } else eax=0; }")
            path.write_text(text,encoding="utf-8")
            return
    raise ValueError("无法定位原版随机遇敌入口")


def apply_local_media_route(directory, sources):
    # 004A9C60 已保存请求。正音轨先经过 004A6E90 播放，再进入 004A9C89 的盘号判断。
    # 非正值走 004A9CA6 的介质判断。桌面模式从两处转到正常返回，实际资源仍由原版加载器读取。
    labels = ("L_004A9C89:\n", "L_004A9CA6:\n")
    checks = ("0x004A9C74: mov dword ptr [eax + 0x10], ebx",
              "0x004A9C84: call 0x4a6e90",
              "L_004A9EAD:\n")
    for name in sources:
        path = directory / name
        text = path.read_text(encoding="utf-8")
        if not all(site in text for site in labels):
            continue
        if any(text.count(site) != 1 for site in labels+checks):
            raise ValueError("原版介质请求的入口或返回位置不匹配")
        for site in labels:
            text = text.replace(site,site+"    { extern int fy_uses_local_media(void); "
                "if (fy_uses_local_media()) goto L_004A9EAD; }\n")
        path.write_text(text,encoding="utf-8")
        return
    raise ValueError("无法定位原版介质请求")


def generate_player_catalog(exe, lifter, out, sample):
    # 用固定版工具从玩家二进制生成类型、虚表和函数目录；产物只保存在本地构建目录。
    tools = lifter / "reference" / "pcrecomp" / "tools"
    rtti_seeds, vtable_seeds = out / "rtti_seeds.json", out / "vtable_seeds.json"
    combined, catalog = out / "analysis_seeds.json", out / "function_catalog.json"
    def scan(script, *options):
        subprocess.run([sys.executable, str(tools / script), str(exe), *map(str, options)],
                       cwd=tools.parent, check=True)
    scan("cpp/rtti.py", "-o", out / "rtti.json", "--seeds", rtti_seeds)
    scan("cpp/vtable_scan.py", "-o", out / "vtables.json", "--seeds", vtable_seeds)
    dump(combined, json.loads(rtti_seeds.read_text(encoding="utf-8")) +
                   json.loads(vtable_seeds.read_text(encoding="utf-8")))
    scan("disasm/disasm32.py", "-o", catalog, "--seed-functions", combined)
    data = json.loads(catalog.read_text(encoding="utf-8"))
    if sample == "provided":
        # 该样本中 004A6BE0 跳到自己的公共返回段。保留它与所属函数的连续边界。
        by_address = {row["address"]: row for row in data["functions"]}
        body, tail = by_address.get(0x004A6BE0), by_address.get(0x004A6DDB)
        if not body or not tail or body["end"] != tail["address"] or tail["end"] != 0x004A6DEC:
            raise ValueError("本地函数目录的公共返回段与已确认布局不一致")
        body["end"] = tail["end"]
        body["size"] = body["end"] - body["address"]
        data["functions"].remove(tail)
        dump(catalog, data)
    return catalog


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exe', type=Path)
    parser.add_argument('--sample', choices=tuple(SAMPLE_DIGESTS), default='original', help='明确选择原始档案或用户完整资产中的现成 EXE')
    parser.add_argument('--cc', default='clang' if sys.platform=='win32' else 'gcc')
    parser.add_argument('--jobs', type=int, choices=range(1, 9), default=2)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--optimization', choices=('0', '2'))
    modes.add_argument('--variant', choices=('release','debug','profile'))
    parser.add_argument('--gpu-test', action='store_true', help='额外执行真实 GPU 表面生命周期和启动诊断（不等于游戏绘制）')
    parser.add_argument('--desktop', action='store_true', help='构建含宿主真实视频后端的实验程序；默认仍为无界面回归')
    parser.add_argument("--build-only", action="store_true", help="仅生成并链接本地程序，不执行无资产启动诊断")
    args = parser.parse_args()
    if not args.variant:
        args.variant = 'release' if args.optimization == '2' else 'debug'
    args.optimization = '0' if args.variant == 'debug' else '2'
    windows = sys.platform == 'win32'
    if sys.platform not in ('linux', 'win32') or sys.maxsize < 2**32:
        parser.error('需要 Linux 或 Windows x64 环境。')
    if windows and (not args.desktop or not args.build_only):
        parser.error('Windows 首个测试版使用 --desktop --build-only；运行由本地入口负责。')
    if not os.environ.get("FY_FONT_CJK"):
        parser.error("请设置 FY_FONT_CJK 为有效字体路径（TTC 另设 FY_FONT_CJK_FACE），可选 FY_FONT_LATIN")
    # 子进程在独立工作目录运行，因此把用户字体路径先转换成绝对路径。
    for key in ('FY_FONT_CJK', 'FY_FONT_LATIN'):
        if os.environ.get(key):
            font = Path(os.environ[key]).resolve()
            if not font.is_file():
                parser.error(f'{key} 指向不存在的字体文件：{font}')
            os.environ[key] = str(font)
    exe = args.exe.resolve()
    sample = PE(exe, args.sample)
    out = sample_build_dir(ROOT, args.sample)
    gen = out/'generated'
    # 每次正式构建都重新解包、生成和编译；旧对象不得影响结果。
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    from upstream_source import source_archive
    if player_build(ROOT):
        # 在分析游戏前准备完所有联网依赖。每个归档独立下载及校验。
        print('预下载源码依赖，完成后开始分析游戏',flush=True)
        dependencies = ("pcrecomp-main", "x86-recomp-lifter-main", "SDL-release-3.4.22",
                        "freetype-2.15.0", "stb_vorbis")
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as downloads:
            for i, future in enumerate(concurrent.futures.as_completed(
                    [downloads.submit(source_archive,name) for name in dependencies]),1):
                print(f'已准备源码依赖：{future.result().name}',flush=True)
                print(f'[progress] {36+i}',flush=True)
    lifter, upstream, _ = unpack(out/'upstream')
    print('正在从固定源码构建 SDL3', flush=True)
    if windows:
        # Windows 统一 CMake 工程负责静态依赖及其系统库传递，不混用 Linux 链接参数。
        sdl_source = build_sdl(out/'sdl', args.jobs, extract_only=True)
        ft_source = build_freetype(out/'ft', args.jobs, extract_only=True)
        sdl_include = sdl_source/'include'
    else:
        sdl_include, sdl_library = build_sdl(out/'sdl', args.jobs, desktop=args.desktop)
        ft_include, ft_library = build_freetype(out/'ft', args.jobs)
    if player_build(ROOT):
        print("正在分析原版游戏代码",flush=True)
        print("[progress] 45",flush=True)
    catalog = ROOT/'source/config/analysis/function_catalog.json'
    # 内部研究可复用已核对的目录。干净的公开源码和玩家包从本机样本生成目录。
    if player_build(ROOT) or not catalog.is_file():
        catalog = generate_player_catalog(exe, lifter, out, args.sample)
    # 间隙种子和生成的 C 始终来自当前已核验的原版输入。
    subprocess.run([sys.executable, str(lifter/'tools/gap_seeds.py'), str(exe), str(catalog), '-o', str(out/'gaps.json')], check=True)
    if player_build(ROOT):
        print("正在生成可编译的游戏代码",flush=True)
        print("[progress] 55",flush=True)
    subprocess.run([sys.executable, str(TOOLS/'lift_driver.py'), 'current', str(exe), str(catalog), str(out/'gaps.json'), str(upstream), str(gen)], check=True)
    result = {'scope': 'x64 静态重编译启动探针', 'platform': sys.platform, 'sample': args.sample, 'sample_sha256': sample.sha256, 'variant': args.variant, 'optimization': args.optimization, 'desktop': args.desktop, 'units': [], 'linked': False, 'runs': {}}
    manifest = out/'report.json'
    report = json.loads((gen/'report.json').read_text(encoding='utf-8'))
    if report['engine'] != 'current' or report['status'] != 'GENERATED' or report['dispatch_entries'] != 6632:
        raise ValueError('生成报告不匹配。')
    # 仅在派生副本补丁中把已知的静默错误变成可观察的失败；原始上游和原始生成文件保持不变。
    src = out/'strict_generated'
    if src.exists():
        shutil.rmtree(src)
    shutil.copytree(gen, src)
    counts = {'unsupported': 0, 'int3': 0}
    for name in report['sources']:
        path = src/name
        data = path.read_text(encoding='utf-8')
        data, count = re.subn(r'; /\* UNIMPLEMENTED: ([^*]+) \*/ /\* (0x[0-9A-Fa-f]+):[^\n]*\*/', lambda m: f'fprintf(stderr, "[未实现指令] VA={m[2]}\\n"); abort();', data)
        counts['unsupported'] += count
        data, count = re.subn(r'/\* int3 breakpoint \*/ \{ RECOMP_REGS_OUT\(\); return; \}', lambda m: 'fprintf(stderr, "[未实现 INT3]\\n"); abort();', data)
        counts['int3'] += count
        path.write_text(data, encoding='utf-8')
    if counts != {'unsupported': 4, 'int3': 1}:
        raise ValueError(f'严格补丁匹配数量异常：{counts}')
    result['strict_sites'] = counts
    # 对照原版 004A3B95 的槽号及清理路径。拒绝坏档必须发生在释放游戏对象之前。
    apply_save_guard(src, report["sources"])
    apply_scene_far_clip(src, report["sources"])
    apply_exploration_movement(src, report["sources"])
    apply_exploration_camera(src, report["sources"])
    apply_render_clock(src, report["sources"])
    apply_random_encounter_switch(src, report["sources"])
    apply_local_media_route(src, report["sources"])
    # 修改派生头文件中的间接分派缺失分支，避免上游默认返回零后继续运行。
    inc = out/'include'
    inc.mkdir(exist_ok=True)
    header = (upstream/'runtime/recomp32/recomp_types.h').read_text(encoding='utf-8')
    for old in ('fprintf(stderr, "ICALL: unresolved VA 0x%08X from 0x%08X\\n", _va, g_cur_func);',
                'fprintf(stderr, "ITAIL: unresolved VA 0x%08X from 0x%08X\\n", va, g_cur_func);'):
        if header.count(old) != 1:
            raise ValueError('无法定位严格间接分派补丁')
        header = header.replace(old, '{ '+old+' abort(); }')
    (inc/'recomp_types.h').write_text(header, encoding='utf-8')
    hle = upstream/'runtime/win32hle'
    names = 'host_lite guest_mem pe_loader kernel32 kernel32_crt kernel32_ext hle_path module ole32'.split()
    # 上游头文件会优先查找自己的同目录，因此拷贝 HLE 源和头到同一个隔离目录。
    hlecopy = out/'hle'
    if hlecopy.exists():
        shutil.rmtree(hlecopy)
    shutil.copytree(hle, hlecopy)
    from audio_port import prepare_audio
    audio_source = prepare_audio(hlecopy)
    from mmio_port import prepare_mmio
    mmio_source = prepare_mmio(hlecopy)
    generate_tables(inc)
    # 仅将校验后的单文件 OGG 解码器放入私有构建目录，目标机无需另装 DLL。
    shutil.copyfile(source_archive('stb_vorbis'),inc/'stb_vorbis.c')
    # 固定 SDL 着色器派生只写入当前构建目录。
    from scene_shader import prepare_scene_shader
    prepare_scene_shader(sdl_include.parent / "src/render/gpu/shaders", inc / "fy_scene.vert.spv.h")
    sources = [src/n for n in report['sources']] + [hlecopy/(n+'.c') for n in names] + [audio_source, mmio_source] + [TOOLS.parent/'src'/n for n in ('boot_probe.c','locale_hle.c','text_codec.c','ddraw_probe.c','gpu_targets.c','font_hle.c','mixer_hle.c','audio_test.c','gamepad_hle.c','ifc_mouse_hle.c','bitmap_hle.c','gpu_sprite.c','gpu_scene.c','mmio_test.c')]
    if windows:
        from windows_build import build_windows
        program = build_windows(out, sources, hlecopy, inc, sdl_source, ft_source, args, result, manifest)
        if program is None:
            return 1
        result['program_sha256'] = hashlib.sha256(program.read_bytes()).hexdigest()
        dump(manifest, result)
        print('Windows 构建完成（尚未进行游戏运行验收）：'+str(program))
        return 0
    obj = out/'objects'
    obj.mkdir(exist_ok=True)
    flags = ['-std=gnu11', '-m64', '-O'+args.optimization, '-fno-strict-aliasing', '-DRECOMP_TRACE', '-DFY_SAMPLE_PROVIDED='+str(int(args.sample == 'provided')), '-I'+str(inc), '-I'+str(hlecopy), '-I'+str(sdl_include), '-I'+str(sdl_include.parent/'src/render/gpu/shaders'), *['-I'+str(p) for p in ft_include], '-pthread']
    if args.variant!='release':
        flags.extend(['-g','-fno-omit-frame-pointer'])
    def compile_one(path):
        target = obj/(path.stem+'.o')
        target.unlink(missing_ok=True)
        with (obj/(path.stem+'.log')).open('wb') as log:
            code = subprocess.run([args.cc, *flags, '-c', str(path), '-o', str(target)], stdout=log, stderr=subprocess.STDOUT).returncode
        return {'source': path.name, 'exit': code, 'passed': code == 0 and target.exists()}
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for row in pool.map(compile_one, sources):
            print(row, flush=True)
            result['units'].append(row)
            dump(manifest, result)
    if not all(x['passed'] for x in result['units']):
        return 1
    program = out/'boot_probe'
    program.unlink(missing_ok=True)
    # 桌面 SDL 静态库可能依赖系统 X11/音频库；从本次生成的 pc 获取私有链接参数。
    # SDL 自身直接使用刚编译的归档，不能因 pc 的安装路径而混用系统 SDL。
    sdl_extra = []
    if args.desktop:
        pc = sdl_library.parent/'sdl3.pc'
        flags_pc = subprocess.check_output(['pkg-config','--static','--libs',str(pc)],text=True)
        sdl_extra = [flag for flag in shlex.split(flags_pc) if flag != '-lSDL3' and flag != '-L/usr/local/lib']
    with (out/'link.log').open('wb') as log:
        rc = subprocess.run([args.cc, *[str(obj/(p.stem+'.o')) for p in sources], str(sdl_library), str(ft_library), *sdl_extra, '-pthread', '-lm', '-ldl', '-o', str(program)], stdout=log, stderr=subprocess.STDOUT).returncode
    result['linked'] = rc == 0 and program.exists()
    dump(manifest, result)
    if not result['linked']:
        return 1
    if args.build_only:
        # 本地桌面构建只以实际链接及构建报告为准，运行验收由独立入口执行。
        result['program_sha256'] = hashlib.sha256(program.read_bytes()).hexdigest()
        dump(manifest, result)
        print('构建完成（尚未进行游戏运行验收）：'+str(program))
        return 0
    # 在独立目录且禁用 core dump，限制诊断运行时间；不接触原始样本旁的资产。
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    work = out/'run'
    work.mkdir(exist_ok=True)
    for mode in (('map', 'boot', 'gpu-map', 'gpu-boot', 'gpu-pad-boot') if args.gpu_test else ('map', 'boot')):
        with (out/(mode+'.log')).open('wb') as log:
            try:
                rc = subprocess.run([str(program), '--'+mode, str(exe)], cwd=work, stdout=log, stderr=subprocess.STDOUT, timeout=20,
                                    env={**os.environ, 'HLE_FILETRACE': '1'}).returncode
            except subprocess.TimeoutExpired:
                rc = 'timeout'
        text = (out/(mode+'.log')).read_text(encoding='utf-8', errors='replace')
        result['runs'][mode] = {'exit': rc, 'crt_entered': '[启动里程碑] VA=004B4461' in text,
                                'winmain_entered': '[启动里程碑] VA=004113D0' in text,
                                'font_probe_passed': '[字体 Guest ABI] 通过' in text,
                                'glyph_calls': text.count('[hle] GetGlyphOutlineA'),
                                'locale_probe_passed': '双向/长度/错误/替代=通过' in text,
                                'window_class_probe_passed': '[画刷与窗口类生命周期] 通过' in text,
                                'ddraw_abi_passed': '[DirectDraw ABI 与真实枚举回调] 通过' in text,
                                'sdl_window_lifecycle_passed': '[SDL3 窗口生命周期与 UTF-8 标题] 通过' in text,
                                'sdl_window_created': '[SDL3 窗口对象]' in text,
                                'guest_window_created': '[Guest 窗口创建回调完成]' in text,
                                'message_probe_passed': '[MSG32 ABI] SDL 键鼠事件、过滤、移除、退出消息及边界：通过' in text,
                                'paint_probe_passed': '[窗口更新区及 PAINTSTRUCT32] 通过' in text,
                                'display_mode_probe_passed': '[DirectDraw 显示模式及协作 ABI] 通过' in text,
                                'graphics_init_entered': '[启动里程碑] VA=00412EF0' in text,
                                'surface_requested': '[图形资源请求]' in text,
                                'surface_gpu_created': '[Surface] 实际 GPU 主表面=' in text,
                                'surface_lifecycle_passed': '[Surface GPU 资源及引用生命周期] 通过' in text,
                                'surface_attached': '[Surface] GetAttachedSurface' in text,
                                'clipper_color_probe_passed': '[Clipper、GPU 填充与离屏测色 ABI] 通过' in text,
                                'gpu_blt_readback': next((line for line in text.splitlines() if '[Guest Blt 回读]' in line), None),
                                'game_gpu_fill_count': text.count('[Surface] GPU 整面填充'),
                                'color_scratch_created': '[Surface] RGB565 离屏表面 64x64 ' in text,
                                'text_scratch_created': '[Surface] RGB565 离屏表面 400x20 ' in text,
                                'multi_surface_probe_passed': '[多离屏表面尺寸、隔离和行对齐] 通过' in text,
                                'd3d_depth_lifecycle_passed': '[D3D3、D16 与 Device3 生命周期] 通过' in text,
                                'd3d_device_created': '[D3D3] Device3 逻辑对象=' in text,
                                'depth_created': '[深度] 实际 D16 纹理及清除命令' in text,
                                'texture_enum_entered': '[hle] FY.Device.EnumTextureFormats' in text,
                                'rgb565_upload_passed': '[RGB565 纹理上传及六像素回读] 通过' in text,
                                'viewport_probe_passed': '[Viewport3 描述与生命周期] 通过' in text,
                                'light_probe_passed': '[Light 描述与视口关联] 通过' in text,
                                'material_probe_passed': '[Material3 数据、句柄与 Device3 GetCaps] 通过' in text,
                                'material_growth_probe_passed': '[材质池 513 对象、扩容、句柄与释放] 通过' in text,
                                'clear2_probe_passed': '[Clear2 Guest ABI] 颜色回读、独立深度清除、非法参数：通过' in text,
                                 'scene_probe_passed': '[Scene Guest ABI] 配对、重复开始、未开始结束、再次使用：通过' in text,
                                'deferred_texture_probe_passed': '[Texture2 延迟分配 ABI] Load 前无存储、未加载拒绝、真实分配：通过' in text,
                                'draw_input_probe_passed': '[DrawIndexedPrimitive 输入 ABI] 地址算术、三角形、索引、有限值及场景边界：通过' in text,
                                'first_draw_request': next((line for line in text.splitlines() if '[DrawIndexedPrimitive] caller=' in line), None),
                                'texture_bind_probe_passed': '[Device3 纹理绑定 ABI] 首次上传、六像素、缓存、引用与解绑：通过' in text,
                                'state_probe_passed': '[Device3 渲染、光照与纹理阶段状态记录] 通过' in text,
                                'transform_probe_passed': '[Device3 变换矩阵记录] 通过' in text,
                                'game_light_set_count': text.count('[hle] FY.Light.SetLight'),
                                'directsound_entered': '[hle] dsound.dll#1' in text,
                                'mmio_probe_passed': '[MMIO Guest ABI]' in text and '生命周期：通过' in text,
                                'audio_probe_passed': '[音频 Guest ABI]' in text and '生命周期通过' in text,
                                'audio_device_opened': '[SDL3 音频]' in text,
                                'primary_format_set': '[音频] 主缓冲格式=' in text,
                                'com_initialize_entered': '[hle] CoInitialize' in text,
                                'com_unknown_class_passed': '[COM ABI] 未注册类正确拒绝=通过' in text,
                                'gamepad_probe_passed': '[手柄 Guest ABI] SDL3 虚拟设备、轴、死区、POV、按键、断开、生命周期 通过' in text,
                                'gamepad_enumerated': '[hle] FY.DI.EnumDevices' in text,
                                'gamepad_original_format': '[手柄] 已确认原版 DIJOYSTATE 80 字节布局' in text,
                                'ifc_mouse_probe_passed': '[IFC22 Guest ABI] 无力反馈设备生命周期及边界：通过' in text,
                                'ifc_mouse_destructed': '[IFC22] 无设备对象析构完成' in text,
                                'dib_probe_passed': '[DIB Guest ABI] 通过' in text,
                                'dib_surface_passed': '[DIB 到 RGB565 Guest BitBlt] 通过' in text,
                                'sprite_probe_passed': '[BltFast GPU 色键回读及缓存] 通过' in text,
                                'sprite_draws': text.count('[BltFast GPU]'),
                                'flip_probe_passed': '[Flip Guest ABI] 双向颜色目标交换及回读 通过' in text,
                                'offscreen_flips': text.count('[Flip 离屏]'),
                                'invalid_rect_probe_passed': '[BltFast Guest ABI] 空矩形及越界错误返回 通过' in text,
                                'mci_no_device_passed': '[MCI 无设备 ABI] 通过' in text,
                                'rect_probe_passed': '[RECT32 ABI] 负坐标、清空、空指针、边界：通过' in text,
                                'guest_exception': next((line for line in reversed(text.splitlines()) if 'RaiseException(' in line), None),
                                'ddraw_enumerate_entered': '[hle] DirectDrawEnumerateA' in text,
                                'last_fatal': next((line for line in reversed(text.splitlines()) if 'FATAL:' in line), None)}
        dump(manifest, result)
        if mode == 'map' and rc != 0:
            return 1
    # 游戏尚未完成启动；保留非零退出码，避免调用方误认成游戏验收成功。
    print('诊断结果：'+str(manifest))
    # 显式请求 GPU 自检时，自检失败必须区别于已知游戏启动断点。
    if args.gpu_test and (result['runs']['gpu-map']['exit'] != 0 or not result['runs']['gpu-pad-boot']['gamepad_original_format']):
        return 1
    return 2 if result['runs']['boot']['exit'] != 0 else 0


if __name__ == '__main__':
    sys.exit(main())
