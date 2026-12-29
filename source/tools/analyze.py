"""对已校验的原版游戏进行静态索引，并验证少量 x87 函数的自动提升。"""
import argparse
import collections
import hashlib
import json
import pathlib
import platform
import re
import struct
import subprocess
import sys

from build_layout import build_state

# 与玩家入口使用同一份版本指纹，避免筛选和实编支持各自维护。
SAMPLE_DIGESTS = json.loads((pathlib.Path(__file__).resolve().parents[1] /
                             'config/samples.json').read_text(encoding='utf-8'))
DIGEST = SAMPLE_DIGESTS['original']
SAMPLE_FILENAMES = {'original': 'FongYung.org.exe', 'provided': 'FongYung.exe'}


def sample_build_dir(root, sample):
    """不同二进制分别生成，防止错用另一个样本的生成代码或编译对象。"""
    if sample not in SAMPLE_DIGESTS:
        raise ValueError('未知样本类型')
    state = build_state(root)
    out = state / ('boot_probe' if sample == 'original' else 'boot_probe_provided')
    if out.resolve() != state.resolve() / out.name:
        raise ValueError("样本构建目录必须位于构建工作目录内。")
    return out

# RVA 范围含函数末尾 ret；参数顺序来自函数入口实际读栈的指令。
FUNCTIONS = {'dot3': (0xfef0, 0xff0d, ['a', 'b']),
             'dot2': (0xff10, 0xff25, ['a', 'b']),
             'cross': (0xffe0, 0x1001b, ['out', 'a', 'b'])}


def run(args, **kwargs):
    # 任意工具失败都必须中止，避免把未生成的结果当作通过。
    return subprocess.run(args, check=True, **kwargs)


class PE:
    def __init__(self, path, sample='original'):
        self.data = path.read_bytes()
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        if sample not in SAMPLE_DIGESTS or self.sha256 != SAMPLE_DIGESTS[sample]:
            raise ValueError('EXE 的 SHA-256 与指定样本不匹配；请使用已确认的样本。')
        d = self.data
        pe = struct.unpack_from('<I', d, 0x3c)[0]
        if d[pe:pe+4] != b'PE\0\0' or struct.unpack_from('<H', d, pe+4)[0] != 0x14c:
            raise ValueError('不是预期的 PE32 x86 文件')
        opt = pe+24
        self.entry, self.base = struct.unpack_from('<I8xI', d, opt+16)
        self.image_size = struct.unpack_from('<I', d, opt+56)[0]
        n = struct.unpack_from('<H', d, pe+6)[0]
        sec = opt+struct.unpack_from('<H', d, pe+20)[0]
        self.sections = []
        for i in range(n):
            # 虚拟地址与文件偏移分别保存，不能假设所有 PE 的两者相等。
            name, vs, rva, raw_size, raw = struct.unpack_from('<8s4I', d, sec+i*40)
            self.sections.append(dict(name=name.rstrip(b'\0').decode(), size=vs, rva=rva, raw_size=raw_size, raw=raw))
        self.import_rva = struct.unpack_from('<I', d, opt+104)[0]

    def offset(self, rva):
        for s in self.sections:
            if s['rva'] <= rva < s['rva']+min(s['size'], s['raw_size']):
                return s['raw']+rva-s['rva']
        raise ValueError(f'RVA 不在文件有效段中：{rva:#x}')

    def u32(self, rva):
        return struct.unpack_from('<I', self.data, self.offset(rva))[0]

    def string(self, rva):
        p = self.offset(rva)
        return self.data[p:self.data.index(0, p)].decode('ascii')

    def imports(self):
        # 导入描述符和 thunk 通过 RVA 转换读取；按 IAT 虚拟地址建立查询表。
        result = {}
        p = self.import_rva
        while True:
            oft, _, _, name, ft = struct.unpack_from('<5I', self.data, self.offset(p))
            if not (oft or name or ft):
                return result
            dll = self.string(name)
            i = 0
            while (value := self.u32((oft or ft)+4*i)):
                symbol = f'#{value & 0xffff}' if value & 0x80000000 else self.string(value+2)
                result[self.base+ft+4*i] = f'{dll}!{symbol}'
                i += 1
            p += 20


def decode(objdump, exe):
    # GNU objdump 负责指令解码；这里只读取它的文本输出，不自行猜测 x86 指令长度。
    text = run([objdump, '-d', '-w', '-Mintel', '-j', '.text', str(exe)], capture_output=True, text=True).stdout
    records = {}
    for line in text.splitlines():
        m = re.match(r'^\s*([0-9a-f]+):\s+((?:[0-9a-f]{2} )+)\s*(\S.*)$', line)
        if not m:
            continue
        addr = int(m[1], 16)
        raw = bytes.fromhex(m[2])
        op, _, operands = m[3].partition(' ')
        records[addr] = (raw, op, operands.strip())
    if not records:
        raise RuntimeError('反汇编为空，请检查 GNU objdump。')
    return records


def index(pe, records, output):
    # 线性扫描可能把内嵌数据误识别为指令，因此这里只建立候选索引，不宣称完整函数目录。
    imports = pe.imports()
    calls = collections.Counter()
    indirect = collections.Counter()
    stats = collections.Counter()
    callers = collections.defaultdict(list)
    for addr, (_, op, operands) in records.items():
        if op.startswith('f') and op not in ('fs',):
            stats['fpu_mnemonic_candidates'] += 1
        if 'fs:' in operands:
            stats['fs_references'] += 1
        if op not in ('call', 'jmp'):
            continue
        direct = re.fullmatch(r'0x([0-9a-f]+)(?:\s+.*)?', operands)
        slot = re.fullmatch(r'DWORD PTR (?:ds:)?0x([0-9a-f]+)', operands)
        if direct:
            target = int(direct[1], 16)
            if op == 'call':
                calls[target] += 1
                callers[target].append(addr-pe.base)
                stats['direct_calls'] += 1
                stats['direct_calls_on_decoded_boundary'] += target in records
        elif slot and int(slot[1], 16) in imports:
            indirect[imports[int(slot[1], 16)]] += 1
            stats[f'iat_{op}'] += 1
        else:
            stats[f'unresolved_indirect_{op}'] += 1
    # 地址和统计可以用于后续工具的 seed 复核；不写入反汇编或原始机器码。
    summary = dict(image_base=hex(pe.base), entry_rva=hex(pe.entry), image_size=pe.image_size,
                   sections=pe.sections, imported_symbols=len(imports),
                   import_dll_counts=dict(collections.Counter(s.split('!')[0] for s in imports.values())),
                   decoded_records=len(records), distinct_direct_call_targets=len(calls),
                   distinct_direct_targets_on_decoded_boundary=sum(a in records for a in calls),
                   **stats)
    output.mkdir(parents=True, exist_ok=True)
    (output/'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding='utf-8')
    (output/'call_seeds.json').write_text(json.dumps([dict(rva=hex(a-pe.base), count=n, decoded_boundary=a in records,
                   callers=[hex(x) for x in callers[a]]) for a,n in sorted(calls.items())], indent=2), encoding='utf-8')
    (output/'import_refs.json').write_text(json.dumps(dict(indirect.most_common()), indent=2), encoding='utf-8')
    print(json.dumps(summary, ensure_ascii=False, indent=2), flush=True)


def lift_math(pe, records, output, windows=False):
    # 仅实现三个已确认的无分支纯数学函数；任何未知指令、栈行为或地址都拒绝转换。
    # 先解析 x86 栈参数到寄存器，再把 x87 栈转换成有明确类型的 C 局部变量。
    lines = ['/* 本文件由本地合法样本生成，不作为发行文件分发。 */']
    asm = ['/* 仅供 x64 对照：使用实际原始 x87 算术字节，替换调用边界。 */', '.text']
    for name, (start,end,args) in FUNCTIONS.items():
        ins = []
        pc = pe.base+start
        while pc < pe.base+end:
            raw, op, operands = records[pc]
            if raw != pe.data[pe.offset(pc-pe.base):pe.offset(pc-pe.base)+len(raw)]:
                raise ValueError('反汇编与原始文件不一致')
            ins.append((pc,raw,op,operands))
            pc += len(raw)
        if pc != pe.base+end or ins[-1][2] != 'ret':
            raise ValueError('函数边界不匹配')
        registers = {}
        i = 0
        while i < len(ins) and ins[i][2] == 'mov':
            m = re.fullmatch(r'(eax|ecx|edx),DWORD PTR \[esp\+0x([0-9a-f]+)\]', ins[i][3])
            if not m:
                raise ValueError('未知参数读取方式')
            offset = int(m[2],16)
            if offset % 4 or not 4 <= offset <= len(args)*4:
                raise ValueError('参数偏移不正确')
            registers[m[1]] = args[offset//4-1]
            i += 1
        if set(registers.values()) != set(args):
            raise ValueError('参数映射不完整')
        body = ins[i:-1]
        # 参考路径只复制已经过下面白名单检查的算术体，不执行原版程序入口。
        for suffix, typ in [('f32','float'),('f64','double'),('ext','long double')]:
            lines.append(f'void {name}_{suffix}(float *out, const float *a, const float *b) {{')
            stack = []
            serial = 0
            def emit(expr):
                nonlocal serial
                v = f't{serial}'; serial += 1
                lines.append(f'    {typ} {v} = {expr};')
                return v
            def mem(s):
                m = re.fullmatch(r'DWORD PTR \[(eax|ecx|edx)(?:\+0x([0-9a-f]+))?\]', s)
                if not m or m[1] not in registers:
                    raise ValueError(f'不支持的内存操作数：{s}')
                idx = int(m[2] or '0',16)
                if idx not in (0,4,8):
                    raise ValueError('向量越界')
                return f'{registers[m[1]]}[{idx//4}]'
            for _,_,op,operand in body:
                if op == 'fld':
                    stack.append(emit(f'({typ}){mem(operand)}'))
                elif op == 'fmul':
                    stack[-1] = emit(f'{stack[-1]} * ({typ}){mem(operand)}')
                elif op in ('faddp','fsubp') and operand in ('st(1),st','st(1),st(0)'):
                    rhs = stack.pop(); lhs = stack.pop()
                    stack.append(emit(f'{lhs} {"+" if op=="faddp" else "-"} {rhs}'))
                elif op == 'fstp':
                    dst = mem(operand)
                    if not dst.startswith('out['):
                        raise ValueError('不允许写入输入指针')
                    lines.append(f'    {dst} = (float){stack.pop()};')
                else:
                    raise ValueError(f'不支持的指令：{op} {operand}')
            if name != 'cross':
                lines.append(f'    out[0] = (float){stack.pop()};')
            if stack:
                raise ValueError('x87 栈未恢复')
            lines.append('}')
        raw_body = b''.join(x[1] for x in body)
        (output/f'{name}.bin').write_bytes(raw_body)
        # System V x64 参数分别位于 RDI、RSI、RDX；原 x86 算术体使用 EAX/ECX/EDX 对应的低级编码。
        # 在长模式中相同的内存操作编码使用完整 64 位基址，避免截断宿主指针。
        asm.append(f'.globl ref_{name}')
        if windows:
            # Windows x64 使用 RCX、RDX、R8 传参；先保存至易失寄存器，防止原寄存器映射覆盖参数。
            asm.extend([f'ref_{name}:', '    mov %rcx, %r9', '    mov %rdx, %r10', '    mov %r8, %r11'])
            source = {'out':'%r9','a':'%r10','b':'%r11'}
        else:
            asm.extend([f'.type ref_{name}, @function',f'ref_{name}:', '    mov %rdx, %r8'])
            source = {'out':'%rdi','a':'%rsi','b':'%r8'}
        for reg,arg in registers.items():
            asm.append(f'    mov {source[arg]}, %r{reg[1:]}')
        asm.append(f'    .incbin "{name}.bin"')
        if name != 'cross':
            asm.append(f'    fstps ({source["out"]})')
        asm.append('    ret')
    if not windows:
        asm.append('.section .note.GNU-stack,"",@progbits')
    (output/'generated.c').write_text('\n'.join(lines)+'\n', encoding='utf-8')
    (output/'reference.S').write_text('\n'.join(asm)+'\n', encoding='utf-8')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('exe', type=pathlib.Path)
    p.add_argument('--objdump', default='objdump')
    p.add_argument('--cc', default='gcc')
    p.add_argument('--catalog-only', action='store_true', help='只生成静态索引，不执行参考算术体')
    args = p.parse_args()
    root = pathlib.Path(__file__).resolve().parents[2]
    output = root/'.build'/('probe-'+pathlib.Path(args.cc).name)
    output.mkdir(parents=True, exist_ok=True)
    pe = PE(args.exe)
    records = decode(args.objdump, args.exe)
    index(pe, records, output)
    windows = sys.platform == 'win32'
    lift_math(pe, records, output, windows=windows)
    if not args.catalog_only:
        if (not windows and sys.platform != 'linux') or struct.calcsize('P') != 8 or platform.machine().lower() not in ('x86_64','amd64'):
            raise RuntimeError('实际字节对照夹具要求 x64 Windows/ Linux 和 GNU 兼容编译器。')
        harness = pathlib.Path(__file__).resolve().parent.parent/'src'/'verify.c'
        # 禁用 FMA 和快速数学，避免编译器自行合并改变舍入顺序。
        executable = 'verify.exe' if windows else 'verify'
        run([args.cc, '-O3', '-std=c11', '-Wall', '-Wextra', '-Werror', '-ffp-contract=off', '-fno-fast-math',
             str(harness), 'generated.c', 'reference.S', '-o', executable], cwd=output)
        run([str(output/executable)], cwd=output)


if __name__ == '__main__':
    main()
