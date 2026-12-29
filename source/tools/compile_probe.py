"""编译本地生成的独立版 pcrecomp 源码；不构建游戏宿主。"""
import argparse
import json
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    root = Path(__file__).resolve().parents[2]
    default = root / '.build/pipeline'
    parser.add_argument('--generated', type=Path, default=default/'generated_current')
    parser.add_argument('--runtime', type=Path, default=default/'upstream/pcrecomp-main/runtime/recomp32')
    parser.add_argument('--output', type=Path, default=default/'compile_current')
    parser.add_argument('--cc', default='gcc', help='从 PATH 选择 GCC 或 Clang')
    parser.add_argument('--syntax-only', action='store_true')
    parser.add_argument('--optimization', choices=('0', '2', '3'), default='0')
    args = parser.parse_args()
    # 只接受完整生成报告声明的独立版输出，不能把中断产生的部分文件算作完整编译。
    report = json.loads((args.generated/'report.json').read_text(encoding='utf-8'))
    if report.get('status') != 'GENERATED' or report.get('engine') != 'current':
        raise ValueError('需要独立版 pcrecomp 的完整生成报告。')
    sources = report['sources']
    if len(sources) != report['stats']['files'] + 1 or len(set(sources)) != len(sources):
        raise ValueError('编译单元数量与生成报告不符。')
    if not (args.runtime/'recomp_types.h').is_file():
        raise FileNotFoundError('缺少独立版 pcrecomp 配套运行时头文件。')
    args.output.mkdir(parents=True, exist_ok=True)
    result = {'compiler': args.cc, 'syntax_only': args.syntax_only, 'optimization': args.optimization,
              'linked': False, 'executed': False, 'units': []}
    # 每个单元独立编译并保留日志。清除旧对象，避免失败时被误认为新编译成功。
    for name in sources:
        source = args.generated/name
        obj = args.output/(source.stem+'.o')
        obj.unlink(missing_ok=True)
        command = [args.cc, '-std=gnu11', '-m64', '-I'+str(args.runtime)]
        command += ['-fsyntax-only'] if args.syntax_only else ['-O'+args.optimization, '-c', '-o', str(obj)]
        command.append(str(source))
        print('检查：'+name, flush=True)
        with (args.output/(name+'.log')).open('wb') as log:
            code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT).returncode
        passed = code == 0 and (args.syntax_only or obj.is_file())
        result['units'].append({'source': name, 'exit_code': code, 'passed': passed})
        # 每完成一个单元就保存结果，失败不会丢失已完成的证据。
        result['complete'] = len(result['units']) == len(sources) and all(r['passed'] for r in result['units'])
        (args.output/'report.json').write_text(json.dumps(result, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    return 0 if result['complete'] else 1


if __name__ == '__main__':
    sys.exit(main())
