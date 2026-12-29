# SPDX-License-Identifier: GPL-3.0-only
"""从固定 pcrecomp 源码提取只读 MMIO 接口，隔离尚未接管的 WinMM 设备。"""
from pathlib import Path


def prepare_mmio(hle: Path):
    # 原版仅导入五个 MMIO 函数。保留上游 RIFF 遍历算法，不登记静音 waveOut 等无关接口。
    upstream = (hle / 'winmm.c').read_text(encoding='utf-8')
    start = upstream.index('#define MMIOERR_CANNOTOPEN')
    end = upstream.index('static void m_mmioGetInfo', start)
    text = upstream[start:end]
    # 不支持调用方自备内存、写入及直接缓冲接口；游戏实际使用文件读取。
    text = text[:text.index('static void mmio_info')] + text[text.index('static void m_mmioOpenA'):]
    a = text.index('    if (info && MEM32(info + 4)')
    b = text.index('    uint32_t h = hle_handle_alloc', a)
    text = text[:a] + r"""    /* 仅接管文件读取；限制单个文件尺寸，避免损坏资源耗尽 Guest 内存。 */
    if (!m) RET(0, 3);
    char host[1024];
    FILE *f = !(flags & 0x1003u) && name && hle_host_path(name, host, sizeof host) ? fopen(host, "rb") : NULL;
    long n = -1;
    if (f && fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) != 0) n = -1;
    if (info && MEM32(info + 4) == FOURCC_MEM) n = -1;
    m->data = f && n >= 0 && n <= 64L*1024*1024 ? hle_alloc((uint32_t)n + 1) : NULL;
    m->len = n >= 0 && n <= 64L*1024*1024 ? (uint32_t)n : 0;
    m->owns = 1;
    if (!m->data || fread(m->data, 1, m->len, f) != m->len) {
        if (f) fclose(f);
        if (m->data) hle_free(m->data);
        free(m);
        if (info) MEM32(info + 12) = MMIOERR_CANNOTOPEN;
        RET(0, 3);
    }
    fclose(f);
    fprintf(stderr,"[MMIO] 读取文件=%s 字节=%u\n",host,m->len);
""" + text[b:]

    def replace(old, new):
        nonlocal text
        if text.count(old) != 1:
            raise ValueError('固定 MMIO 源码补丁匹配失败：' + old[:80])
        text = text.replace(old, new)

    # Handle 表满时释放已经打开的资源；读取长度用有符号 LONG 检查。
    replace('    if (info) MEM32(info + 12) = 0;',
            '    if (!h) { hle_free(m->data); free(m); if (info) MEM32(info+12)=MMIOERR_CANNOTOPEN; RET(0,3); }\n    if (info) MEM32(info + 12) = 0;')
    replace('    if (!m) RET(0xFFFFFFFFu, 3);',
            '    if (!m || (int32_t)A32(2)<0 || (A32(2) && !A32(1)) || m->pos>m->len) RET(0xFFFFFFFFu, 3);')
    replace('    memcpy(APTR(1), m->data + m->pos, n);','    if (n) memcpy(APTR(1), m->data + m->pos, n);')
    # 原版没有导入写入与定位接口，不把上游未验证分支带入正式注册表。
    text = text[:text.index('static void m_mmioWrite')] + text[text.index('static void m_mmioDescend'):]
    replace('    uint32_t end = parent ? MEM32(parent + 12) + MEM32(parent + 4) : m ? m->len : 0;\n    if (!m) RET(MMSYSERR_ERROR, 4);\n    if (end > m->len) end = m->len;',
            '    if (!m || !ck) RET(MMSYSERR_ERROR,4);\n    uint64_t bound = parent ? (uint64_t)MEM32(parent+12)+MEM32(parent+4) : m->len;\n    if (bound>m->len) RET(MMIOERR_CHUNKNOTFOUND,4);\n    uint32_t end=(uint32_t)bound;')
    replace('        if (m->pos + 8 > end)', '        if (m->pos > end || end-m->pos < 8)')
    replace('        if (list && data + 4 <= end) memcpy(&type, m->data + data, 4);',
            '        /* RIFF 长度与奇数字节填充必须在父块内，避免整数回绕及死循环。 */\n        uint64_t next=(uint64_t)data+size+(size&1u);\n        if (next>end || (list && size<4)) RET(MMIOERR_CHUNKNOTFOUND,4);\n        if (list) memcpy(&type, m->data + data, 4);')
    replace('        m->pos = data + size + (size & 1);','        m->pos = (uint32_t)next;')
    replace('    uint32_t ck = A32(1), to = MEM32(ck + 12) + MEM32(ck + 4);\n    if (!m) RET(MMSYSERR_ERROR, 3);\n    to += to & 1;\n    m->pos = to < m->len ? to : m->len;',
            '    uint32_t ck=A32(1);\n    if (!m || !ck) RET(MMSYSERR_ERROR,3);\n    uint64_t to=(uint64_t)MEM32(ck+12)+MEM32(ck+4);\n    to+=to&1u;\n    if (to>m->len) RET(MMIOERR_CHUNKNOTFOUND,3);\n    m->pos=(uint32_t)to;')
    # 保留上游许可；派生文件不随源码包分发，只在 .build 生成。
    target = hle / 'mmio_readonly.c'
    target.write_text(
        '/* 派生自固定 pcrecomp runtime/win32hle/winmm.c，保留上游许可。 */\n'
        '#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include "win32hle.h"\n'
        '#define MMSYSERR_ERROR 1u\n' + text +
        'const win32hle_shim fy_mmio_shims[]={\n'
        '    {"mmioOpenA",m_mmioOpenA},{"mmioClose",m_mmioClose},{"mmioRead",m_mmioRead},\n'
        '    {"mmioDescend",m_mmioDescend},{"mmioAscend",m_mmioAscend},{0,0}\n};\n',
        encoding='utf-8')
    return target
