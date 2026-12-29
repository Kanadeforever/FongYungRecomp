"""调用真实上游提升 API；只生成本地 C，不声称已具备完整宿主运行时。"""
import argparse
from collections import Counter
import json
from pathlib import Path
import sys


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('engine', choices=('checked', 'current'))
    for name in ('exe', 'catalog', 'seeds', 'upstream', 'output'):
        p.add_argument(name, type=Path)
    a = p.parse_args()
    catalog = json.loads(a.catalog.read_text(encoding='utf-8'))
    raw_seeds = json.loads(a.seeds.read_text(encoding='utf-8'))
    # 各上游输出可能使用整数、十六进制字符串或含 address 字段的对象。
    def address(value):
        if isinstance(value, dict):
            value = value.get('address', value.get('address_hex'))
        return int(value, 0) if isinstance(value, str) else int(value)
    seeds = sorted({address(row) for row in raw_seeds})
    if a.engine == 'checked':
        # 保持其内置 pcrecomp 与检查式提升器的配套关系。
        sys.path.insert(0, str(a.upstream/'tools'))
        from lift_game import collect_functions, emit_functions, emit_dispatch
        from audit_traps import parse_traps
        info, imports, decoder, functions, rejected = collect_functions(
            a.exe, catalog['functions'], seeds, label='FongYung', max_entries=30000, compact=True)
        report = emit_functions(a.output, imports, decoder, functions, label='FongYung')
        emit_dispatch(a.output/'recomp_dispatch.c', functions, ['recomp_funcs.h'])
        sites = Counter()
        for source in report['sources']:
            sites.update(parse_traps((a.output/source).read_text(encoding='utf-8')))
        report.update(rejected_entries=rejected, unique_explicit_traps=len(sites),
                      trap_sites=[{'address': hex(va), 'reason': reason, 'occurrences': n}
                                  for (va, reason), n in sorted(sites.items())])
    else:
        # 新版独立 pcrecomp 有自己的 drive32，单独调用，不移植其内部 API 到旧快照。
        t = a.upstream/'tools'
        sys.path[:0] = [str(t/'lift'), str(t/'pe'), str(t/'disasm')]
        from drive32 import lift_image
        stats, entries = lift_image(str(a.exe), str(a.catalog), str(a.output), seeds=seeds)
        # drive32 只输出模块级 DLL 分派表；独立程序还需要全局声明和单映像分派表。
        # 使用提升器返回的完整入口集合，不依赖猜测或从旧目录读取声明。
        addresses = sorted(set(entries))
        header = ['#pragma once', '#include <stdint.h>']
        header.extend(f'void sub_{va:08X}(void);' for va in addresses)
        (a.output/'recomp_funcs.h').write_text('\n'.join(header)+'\n', encoding='utf-8')
        dispatch = ['#include "recomp_types.h"', '#include "recomp_funcs.h"',
                    'const recomp_dispatch_entry_t recomp_dispatch_table[] = {']
        dispatch.extend(f'    {{0x{va:08X}u, sub_{va:08X}}},' for va in addresses)
        dispatch.extend(['};', f'const uint32_t recomp_dispatch_count = {len(addresses)};'])
        (a.output/'recomp_dispatch.c').write_text('\n'.join(dispatch)+'\n', encoding='utf-8')
        report = {'stats': stats, 'dispatch_entries': len(addresses),
                  'sources': sorted(p.name for p in a.output.glob('recomp_[0-9]*.c')) + ['recomp_dispatch.c']}
    report['status'] = 'GENERATED'
    report['engine'] = a.engine
    report['compiled'] = False
    (a.output/'report.json').write_text(json.dumps(report, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    print('已生成待检查的本地 C；尚未编译或运行。')


if __name__ == '__main__':
    main()
