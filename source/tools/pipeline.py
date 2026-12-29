"""使用固定上游快照建立函数目录并执行检查式 C 提升，生成内容写入 .build。"""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from analyze import PE
from upstream_source import extract_source

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parents[1]

def dump(path, data):
    # 原子替换，失败中断时保留最后一份完整记录。
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(data, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    tmp.replace(path)


def load(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def unpack(destination):
    # 用户按固定 URL 下载源码；校验内容树和内置 pcrecomp，避免混用不同版本。
    for name in ('pcrecomp-main', 'x86-recomp-lifter-main'):
        extract_source(name, destination)
    lifter = destination / 'x86-recomp-lifter-main'
    pins = load(lifter / 'dependencies-lifter.json')['pcrecomp']['files']
    for row in pins:
        if hashlib.sha256((lifter / row['path']).read_bytes()).hexdigest() != row['sha256']:
            raise ValueError(f'内置工具校验失败：{row["path"]}')
    return lifter, destination / 'pcrecomp-main', len(pins)


def run_stage(status, manifest, name, command, cwd, expected=()):
    # 每一步单独记录实际退出码和结果是否可读，不能把部分输出误认为成功。
    print(f'正在运行：{name}', flush=True)
    logfile = manifest.parent / (name + '.log')
    with logfile.open('wb') as log:
        result = subprocess.run([sys.executable, *map(str, command)], cwd=cwd,
                                stdout=log, stderr=subprocess.STDOUT,
                                env={**os.environ, 'PYTHONUTF8': '1'})
    valid = result.returncode == 0
    if valid:
        try:
            for path in expected:
                load(path)
        except (OSError, ValueError):
            valid = False
    status['stages'].append({'name': name, 'exit_code': result.returncode, 'passed': valid})
    dump(manifest, status)
    if not valid:
        raise RuntimeError(f'{name} 失败，详细日志：{logfile}')


def metadata(exe, lifter, current, out, status, manifest, prior_calls):
    # 两个版本各自执行 PE 与 RTTI 工具，不将内置版本的代码替换为独立版本。
    for tag, upstream in [('current', current), ('vendor', lifter / 'reference/pcrecomp')]:
        t = upstream / 'tools'
        pe = out / f'pe_{tag}.json'
        rtti = out / f'rtti_{tag}.json'
        seeds = out / f'rtti_seeds_{tag}.json'
        run_stage(status, manifest, f'pe_{tag}', [t/'pe/pe_analyze.py', exe, '--json', pe], upstream, [pe])
        run_stage(status, manifest, f'rtti_{tag}', [t/'cpp/rtti.py', exe, '-o', rtti, '--seeds', seeds], upstream, [rtti, seeds])
        run_stage(status, manifest, f'rtti_selftest_{tag}', [t/'cpp/rtti.py', '--selftest'], upstream)
    a, b = load(out/'rtti_current.json'), load(out/'rtti_vendor.json')
    methods = {row['address'] for row in load(out/'rtti_seeds_current.json')}
    status['metadata'] = {'pe_equal': load(out/'pe_current.json') == load(out/'pe_vendor.json'),
                          'rtti_equal': a == b, 'classes': len(a['classes']),
                          'rtti_method_seeds': len(methods)}
    if prior_calls is not None:
        status['metadata'].update(direct_call_seed_overlap=len(methods & prior_calls),
                                  not_in_prior_direct_call_seeds=len(methods - prior_calls))
    dump(manifest, status)


def structural_scan(exe, upstream, out, prior_calls):
    # 仅执行上游的结构扫描部分：用 PE 的代码范围提供地址检查，不伪装成 Capstone 解码器。
    # 输出只是候选虚表，不作为全程序提升的强制种子。
    sys.path.insert(0, str(upstream/'tools/cpp'))
    import vtable_scan as v
    from pe_analyze import analyze_pe
    info = analyze_pe(str(exe))
    class CodeRange:
        def is_code_address(self, address):
            return any(s.is_code and info.image_base + s.virtual_address <= address <
                       info.image_base + s.virtual_address + min(s.virtual_size, s.raw_size)
                       for s in info.sections)
    tables = v.filter_vtables(v.find_vtables(CodeRange(), info.sections, info.image_base, exe.read_bytes()))
    entries = {a for table in tables for a in table['entries']}
    rtti = {row['address'] for row in load(out/'rtti_seeds_current.json')}
    dump(out/'structural_candidates.json', tables)
    result = {'candidate_tables': len(tables), 'unique_targets': len(entries),
              'overlap_rtti': len(entries & rtti), 'instruction_probe': False}
    if prior_calls is not None:
        result.update(overlap_prior_direct_calls=len(entries & prior_calls),
                      not_in_either_prior_set=len(entries - (rtti | prior_calls)))
    return result


def full(exe, lifter, current, out, status, manifest, engine):
    # 缺依赖时明确失败；用户可在独立虚拟环境安装，或使用本地 wheel。
    missing = [name for name in ('capstone', 'pefile') if importlib.util.find_spec(name) is None]
    if missing:
        status['missing_dependencies'] = missing
        dump(manifest, status)
        raise RuntimeError('缺少 Python 依赖：' + ', '.join(missing))
    for tag, upstream in [('vendor', lifter/'reference/pcrecomp'), ('current', current)]:
        if engine not in ('both', 'checked' if tag == 'vendor' else 'current'):
            continue
        t = upstream/'tools'
        vtables, vseeds = out/f'vtables_{tag}.json', out/f'vtable_seeds_{tag}.json'
        catalog = out/f'functions_{tag}.json'
        run_stage(status, manifest, f'vtable_{tag}', [t/'cpp/vtable_scan.py', exe, '-o', vtables, '--seeds', vseeds], upstream, [vtables, vseeds])
        # 合并经过 RTTI 与实际解码筛选的种子，保留两者的独立原始结果。
        merged = out/f'seeds_{tag}.json'
        seeds = load(out/f'rtti_seeds_{tag}.json') + load(vseeds)
        dump(merged, seeds)
        run_stage(status, manifest, f'disasm_{tag}', [t/'disasm/disasm32.py', exe, '-o', catalog, '--seed-functions', merged], upstream, [catalog])
        if tag == 'vendor':
            aug, gaps = out/'functions_aug.json', out/'seeds_gaps.json'
            run_stage(status, manifest, 'augment', [lifter/'tools/augment_catalog.py', exe, catalog, vtables, '-o', aug], lifter, [aug])
            run_stage(status, manifest, 'gaps', [lifter/'tools/gap_seeds.py', exe, aug, '-o', gaps], lifter, [gaps])
            run_stage(status, manifest, 'lift_checked', [TOOLS/'lift_driver.py', 'checked', exe, aug, gaps, lifter, out/'generated_checked'], lifter, [out/'generated_checked/report.json'])
        else:
            run_stage(status, manifest, 'lift_current', [TOOLS/'lift_driver.py', 'current', exe, catalog, merged, upstream, out/'generated_current'], upstream, [out/'generated_current/report.json'])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('exe', type=Path)
    p.add_argument('--metadata-only', action='store_true')
    p.add_argument('--engine', choices=('checked', 'current', 'both'), default='checked')
    args = p.parse_args()
    exe = args.exe.resolve()
    PE(exe)  # 仅允许经过 SHA-256 核验的原版，不修改样本。
    out = ROOT/'.build/pipeline'
    # 保留上一次结果。每次分析使用独立输出目录，避免旧 JSON 掩盖失败。
    if out.exists():
        previous = ROOT/'.build/pipeline.previous'
        if previous.exists():
            shutil.rmtree(previous)
        out.rename(previous)
    out.mkdir(parents=True)
    manifest = out/'status.json'
    status = {'scope': '静态研究，不是游戏构建', 'stages': [], 'complete': False,
              'mode': 'metadata' if args.metadata_only else args.engine}
    dump(manifest, status)
    try:
        lifter, current, count = unpack(out/'upstream')
        status['verified_vendor_files'] = count
        # 历史种子只用于对照。公开源码没有该文件时仍运行完整分析。
        prior_seeds = ROOT/'source/config/analysis/call_seeds.json'
        prior_calls = ({int(row['rva'], 16) + 0x400000 for row in load(prior_seeds)}
                       if prior_seeds.is_file() else None)
        metadata(exe, lifter, current, out, status, manifest, prior_calls)
        status['structural_scan'] = structural_scan(exe, current, out, prior_calls)
        if not args.metadata_only:
            full(exe, lifter, current, out, status, manifest, args.engine)
        status['complete'] = True
    except Exception as e:
        status['error'] = str(e)
        raise
    finally:
        dump(manifest, status)
    print(f'静态阶段结束：{manifest}（尚未编译或运行游戏）')


if __name__ == '__main__':
    main()
