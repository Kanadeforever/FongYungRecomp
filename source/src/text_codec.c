/* SPDX-License-Identifier: GPL-3.0-only */
#include "text_codec.h"
/* 构建时使用 Python 标准 CP950 编解码器生成映射表，与原版游戏资产无关。
 * 不依赖操作系统当前语言，也不要求 SDL 的内部 iconv 支持传统代码页。 */
#include "cp950_table.inc"

/* 消费一个字符。ASCII 占一个字节，其他字符查双字节表。
 * 零表项表示未定义编码，不能静默替换为问号。 */
static int next_char(const uint8_t *in, size_t n, size_t *i, uint16_t *u) {
    unsigned a=in[(*i)++];
    if (a<0x80) { *u=(uint16_t)a; return 1; }
    if (a<0x81 || a>0xfe || *i>=n) return 0;
    *u=cp950_table[a-0x81][in[(*i)++]];
    return *u!=0;
}
int fy_cp950_decode(const uint8_t *input, size_t size, unsigned encoding,
                    uint8_t *output, size_t capacity, size_t *written) {
    if (!written) return FY_TEXT_INVALID;
    *written=0;
    if ((!input && size) || (encoding!=FY_UTF8 && encoding!=FY_UTF16LE)) return FY_TEXT_INVALID;
    /* 先验证全部输入并计算长度。长度查询与实际写入执行相同的规则。 */
    size_t needed=0,i=0;
    uint16_t u;
    while (i<size) {
        if (!next_char(input,size,&i,&u)) return FY_TEXT_INVALID;
        size_t add=encoding==FY_UTF16LE ? 2 : (u<0x80 ? 1 : u<0x800 ? 2 : 3);
        if (needed>SIZE_MAX-add) return FY_TEXT_INVALID;
        needed+=add;
    }
    *written=needed;
    if (!output) return FY_TEXT_OK;
    if (capacity<needed) return FY_TEXT_SMALL;
    /* 映射表仅含 BMP 字符；UTF-16LE 明确按低字节在前输出，避免依赖 wchar_t 宽度。 */
    size_t pos=0;
    i=0;
    while (i<size) {
        if (!next_char(input,size,&i,&u)) return FY_TEXT_INVALID;
        if (encoding==FY_UTF16LE) {
            output[pos++]=(uint8_t)u; output[pos++]=(uint8_t)(u>>8);
        } else if (u<0x80) {
            output[pos++]=(uint8_t)u;
        } else if (u<0x800) {
            output[pos++]=(uint8_t)(0xc0|(u>>6)); output[pos++]=(uint8_t)(0x80|(u&63));
        } else {
            output[pos++]=(uint8_t)(0xe0|(u>>12)); output[pos++]=(uint8_t)(0x80|((u>>6)&63));
            output[pos++]=(uint8_t)(0x80|(u&63));
        }
    }
    return FY_TEXT_OK;
}

/* 两遍扫描，先确定全部字符存在 CP950 编码和目标容量，再写入，失败不修改缓冲区。 */
int fy_cp950_encode_utf16le(const uint8_t *input, size_t size,
                          uint8_t *output, size_t capacity, size_t *written) {
    if (!written) return FY_TEXT_INVALID;
    *written=0;
    if ((!input && size) || size%2) return FY_TEXT_INVALID;
    size_t n=0;
    for (size_t i=0;i<size;i+=2) {
        uint16_t u=input[i]|((uint16_t)input[i+1]<<8), v=cp950_reverse[u];
        if (u && !v) return FY_TEXT_INVALID;
        n+=v>255?2:1;
    }
    *written=n;
    if (!output) return FY_TEXT_OK;
    if (capacity<n) return FY_TEXT_SMALL;
    size_t p=0;
    for (size_t i=0;i<size;i+=2) {
        uint16_t u=input[i]|((uint16_t)input[i+1]<<8), v=cp950_reverse[u];
        if (v>255) output[p++]=(uint8_t)(v>>8);
        output[p++]=(uint8_t)v;
    }
    return FY_TEXT_OK;
}
