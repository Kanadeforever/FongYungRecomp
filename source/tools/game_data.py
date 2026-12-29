# SPDX-License-Identifier: GPL-3.0-only
"""从已校验的构建样本生成只含初始化数据的 C 文件，运行时无需原版 EXE。"""
import hashlib
import re
import struct

import pefile


def generate(exe, generated, output, digest):
    # 只接受与重编译代码来自同一次构建的文件，防止地址和数据错配。
    raw = exe.read_bytes()
    if hashlib.sha256(raw).hexdigest() != digest:
        raise ValueError('生成初始化数据时原版样本已变化')
    with pefile.PE(data=raw) as pe:
        opt = pe.OPTIONAL_HEADER
        base = opt.ImageBase
        image = pe.get_memory_mapped_image()
        sections = {s.Name.rstrip(b'\0'): s for s in pe.sections}
        text = sections[b'.text']
        start = text.VirtualAddress
        end = start + text.Misc_VirtualSize
        # 数据段包含静态变量、虚表、导入表及图标。未初始化的空间由宿主清零。
        blocks = {}
        for name in (b'.rdata', b'.data', b'.rsrc'):
            section = sections[name]
            blocks[section.VirtualAddress] = section.get_data()[:section.Misc_VirtualSize]

        # 原版手柄格式描述符在只读段，但它指向的 44 条轴和按键记录位于代码段。
        # 按描述符提取这张表，否则连接手柄时 SetDataFormat 会读到空记录。
        header, stride, flags, size, count, table = struct.unpack_from('<6I', image, 0x4cb378-base)
        if (header, stride, flags, size, count) != (24,16,1,80,44) or not start <= table-base <= end-stride*count:
            raise ValueError('手柄数据格式与已验证的样本不符')
        blocks[table-base] = image[table-base:table-base+stride*count]

        # 老编译器会在代码之间插入跳转表。只取生成代码按下标访问的地址数组，
        # 不携带 PE 文件头或整段原版机器码。部分运行库按负下标或从 1 开始索引。
        refs = {8:set(), 32:set()}
        for path in generated.glob('*.c'):
            for size, addr in re.findall(r'MEM(8|32)\(\w+ (?:\* 4 )?\+ (0x[0-9a-fA-F]+)\)', path.read_text(encoding='utf8')):
                rva = int(addr, 16) - base
                if start <= rva < end:
                    refs[int(size)].add(rva)

        def is_target(pos):
            return start <= pos <= end-4 and start <= struct.unpack_from('<I', image, pos)[0]-base < end

        counts = {}
        for pos in sorted(refs[32]):
            left = right = pos
            if not is_target(pos) and is_target(pos+4):
                left = right = pos+4
            while is_target(left-4):
                left -= 4
            while is_target(right):
                right += 4
            if left == right:
                raise ValueError(f'无法识别跳转表 {base+pos:08X}')
            blocks[left] = image[left:right]
            counts[right] = (right-left)//4
        # 稀疏分支先查相邻的字节表，每个值都必须是对应跳转表的有效下标。
        for pos in sorted(refs[8]):
            limit = counts[pos]
            stop = pos
            while stop < end and image[stop] < limit:
                stop += 1
            if stop == pos:
                raise ValueError(f'无法识别分支索引 {base+pos:08X}')
            blocks[pos] = image[pos:stop]

        # 保留原始虚拟地址布局，已有导入绑定和资源查找代码可直接使用。
        resources = opt.DATA_DIRECTORY[2]
        fields = [base, base, opt.SizeOfImage, base+opt.AddressOfEntryPoint,
                  opt.DATA_DIRECTORY[1].VirtualAddress, resources.VirtualAddress,
                  resources.Size, pe.FILE_HEADER.TimeDateStamp]
        with output.open('w', encoding='utf8', newline='\r\n') as f:
            print('/* 为重编译函数提供原版静态数据和分支索引。 */', file=f)
            print('#include <string.h>\n#include "win32hle.h"\n#include "pe_loader.h"', file=f)
            print('int fy_init_data(pe_image *img) {', file=f)
            print('    *img=(pe_image){'+','.join(map(hex, fields))+'};', file=f)
            print('    if (hle_vm_reserve(img->base,img->span)!=img->base) return 1;', file=f)
            for offset, data in sorted(blocks.items()):
                print(f'    static const unsigned char data_{offset}[]={{', file=f)
                for k in range(0,len(data),32):
                    print('        '+','.join(map(str,data[k:k+32]))+',', file=f)
                print('    };', file=f)
                print(f'    memcpy(hle_ptr(img->base+{offset}),data_{offset},sizeof(data_{offset}));', file=f)
            print('    return 0;\n}', file=f)
