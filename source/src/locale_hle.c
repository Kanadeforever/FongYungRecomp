/* SPDX-License-Identifier: GPL-3.0-only */
/* 将原版 CRT 的 ANSI/OEM 代码页固定为台湾版 CP950。
 * 只实现当前已验证的接口子集，不使用宿主区域设置，也不隐瞒未实现的转换规则。 */
#include <stdint.h>
#include <string.h>
#include "win32hle.h"
#include "text_codec.h"

/* CP_ACP(0)、CP_OEMCP(1)、CP_THREAD_ACP(3) 在单区域诊断进程中统一为 950。 */
static int is_cp950(uint32_t cp) { return cp==0 || cp==1 || cp==3 || cp==950; }
static void get_acp(void) { RET(950,0); }
static void valid_page(void) { RET(is_cp950(A32(0)) || A32(0)==1252 || A32(0)==437,1); }
static void cp_info(void) {
    uint32_t cp=A32(0);
    uint8_t *out=APTR(1);
    if (!out || (!is_cp950(cp) && cp!=1252 && cp!=437)) {
        hle_set_last_error(87); RET(0,2);
    }
    /* Guest CPINFO 为 20 字节：MaxCharSize、DefaultChar[2]、LeadByte[12]、末尾对齐。 */
    memset(out,0,20);
    out[0]=is_cp950(cp)?2:1; out[4]='?';
    if (is_cp950(cp)) { out[6]=0x81; out[7]=0xfe; }
    RET(1,2);
}
static void lead_byte(void) {
    uint32_t c=A32(0)&255;
    RET(c>=0x81 && c<=0xfe,1);
}
static void lead_byte_ex(void) {
    uint32_t c=A32(1)&255;
    RET(is_cp950(A32(0)) && c>=0x81 && c<=0xfe,2);
}
/* 宽字符转换长度以 UTF-16 码元计，-1 包含末尾 NUL。
 * 对非严格输入采用现代 Windows 的替代字符策略；原版资源读取仍坚持严格解码。
 * 尚未对 Windows NLS 的私用区及所有非法双字节组合逐项差分。 */
static size_t replace_decode(const uint8_t *in,size_t size,uint8_t *out) {
    size_t i=0,count=0;
    while(i<size) {
        size_t width=in[i]<0x80?1:2, written=0;
        uint8_t tmp[2];
        if (width>size-i || fy_cp950_decode(in+i,width,FY_UTF16LE,tmp,2,&written)!=FY_TEXT_OK) {
            /* 无法解码的字节不吞掉后续可能有效的字符。 */
            tmp[0]=0xfd; tmp[1]=0xff; width=1;
        }
        if (out) { out[2*count]=tmp[0]; out[2*count+1]=tmp[1]; }
        i+=width; ++count;
    }
    return count;
}
static void mb_to_wide(void) {
    uint32_t cp=A32(0), flags=A32(1);
    const uint8_t *in=APTR(2);
    int32_t n=(int32_t)A32(3), cap=(int32_t)A32(5);
    uint8_t *out=APTR(4);
    if (!is_cp950(cp) || (flags&~9u)) hle_fatal("尚未支持的 MultiByteToWideChar cp=%u flags=%08X",cp,flags);
    if (!in || n==0 || n< -1 || cap<0 || (cap && !out)) { hle_set_last_error(87); RET(0,6); }
    size_t size=n==-1?strlen((const char*)in)+1:(size_t)n, written=0;
    /* 先执行严格查询；仅非严格模式允许转入替代路径。 */
    int rc=fy_cp950_decode(in,size,FY_UTF16LE,NULL,0,&written);
    size_t count=written/2;
    if (rc==FY_TEXT_INVALID) {
        if (flags&8) { hle_set_last_error(1113); RET(0,6); }
        count=replace_decode(in,size,NULL);
        if (cap && (size_t)cap<count) { hle_set_last_error(122); RET(0,6); }
        if (cap) replace_decode(in,size,out);
        fprintf(stderr,"[CP950] 非严格替代路径 caller=%08X bytes=%zu\n",g_cur_func,size);
    } else if (cap) {
        if ((size_t)cap<count) { hle_set_last_error(122); RET(0,6); }
        if (fy_cp950_decode(in,size,FY_UTF16LE,out,(size_t)cap*2,&written)!=FY_TEXT_OK) hle_fatal("CP950 长度查询与转换不一致");
    }
    if (count>INT32_MAX) { hle_set_last_error(87); RET(0,6); }
    RET(count,6);
}
/* 对单个 UTF-16 码元编码。CP950 标准编码器允许少量别名；设置
 * WC_NO_BEST_FIT_CHARS 时，再反向检查是否能保留原来的 Unicode 码元。 */
static size_t encode_unit(const uint8_t *in,uint32_t flags,uint8_t replacement,uint8_t *out,int *used) {
    uint8_t raw[2], back[2]; size_t n=0, m=0;
    int rc=fy_cp950_encode_utf16le(in,2,raw,2,&n);
    if (rc==FY_TEXT_OK && (flags&0x400u) &&
        (fy_cp950_decode(raw,n,FY_UTF16LE,back,2,&m)!=FY_TEXT_OK || m!=2 || memcmp(back,in,2))) rc=FY_TEXT_INVALID;
    if (rc!=FY_TEXT_OK) { raw[0]=replacement; n=1; *used=1; }
    if (out) memcpy(out,raw,n);
    return n;
}
/* UTF-16LE 输入长度以码元计。暂只支持 BMP、单字节默认字符及已观察到的组合旗标；
 * Windows 的完整最佳匹配与组合映射表需要后续在真实 Windows 环境差分验证。 */
static void wide_to_mb(void) {
    uint32_t cp=A32(0), flags=A32(1);
    const uint8_t *in=APTR(2);
    int32_t n=(int32_t)A32(3), cap=(int32_t)A32(5);
    uint8_t *out=APTR(4);
    if (!is_cp950(cp) || (flags&~0x620u)) hle_fatal("尚未支持的 WideCharToMultiByte cp=%u flags=%08X",cp,flags);
    if (!in || n==0 || n< -1 || cap<0 || (cap && !out)) { hle_set_last_error(87); RET(0,8); }
    size_t size=0;
    if (n==-1) { while(in[size] || in[size+1]) size+=2; size+=2; }
    else size=(size_t)n*2;
    /* CRT 使用 WC_COMPOSITECHECK|WC_SEPCHARS 初始化大小写表。组合和代理码元不可静默拆分。 */
    uint8_t replacement=A32(6)?*(const uint8_t*)APTR(6):'?';
    if (replacement>=0x80) hle_fatal("尚不支持多字节默认字符");
    size_t written=0; int used=0;
    for (size_t i=0;i<size;i+=2) {
        uint16_t u=in[i]|((uint16_t)in[i+1]<<8);
        if (u>=0xd800 && u<=0xdfff) hle_fatal("CP950 反向转换尚不支持代理码元");
        if ((flags&0x200u) && u>=0x300 && u<=0x36f) hle_fatal("尚未实现 Unicode 组合规则");
        written+=encode_unit(in+i,flags,replacement,NULL,&used);
    }
    if (written>INT32_MAX) { hle_set_last_error(87); RET(0,8); }
    if (cap && (size_t)cap<written) { hle_set_last_error(122); RET(0,8); }
    if (cap) {
        size_t pos=0;
        for (size_t i=0;i<size;i+=2) pos+=encode_unit(in+i,flags,replacement,out+pos,&used);
    }
    if (used) fprintf(stderr,"[CP950] 反向默认字符替代 caller=%08X\n",g_cur_func);
    if (A32(7)) MEM32(A32(7))=(uint32_t)used;
    RET(written,8);
}

#include "unicode_locale.inc"
/* CRT 优先探测宽字符 API。先实现 CTYPE1 与简单大小写转换，避免退回 CP1252。
 * Unicode 分类/大小写表不是 Windows NLS 的完整替代；其他旗标或非 BMP 输入明确拒绝。 */
static uint16_t read_u16(const uint8_t *p) { return (uint16_t)(p[0]|((uint16_t)p[1]<<8)); }
static void write_u16(uint8_t *p,uint16_t u) { p[0]=(uint8_t)u; p[1]=(uint8_t)(u>>8); }
static size_t wide_count(const uint8_t *p,int32_t n) {
    if (n>0) return (size_t)n;
    size_t k=0; while(read_u16(p+2*k)) ++k;
    return k+1;
}
static void string_type_w(void) {
    const uint8_t *in=APTR(1); int32_t n=(int32_t)A32(2); uint8_t *out=APTR(3);
    if (A32(0)!=1 || !in || !out || n==0 || n< -1) { hle_set_last_error(87); RET(0,4); }
    size_t count=wide_count(in,n);
    for (size_t i=0;i<count;i++) {
        uint16_t u=read_u16(in+2*i);
        if (u>=0xd800 && u<=0xdfff) hle_fatal("CTYPE1 尚不支持代理码元");
        write_u16(out+2*i,unicode_ctype[u]);
    }
    RET(1,4);
}
static void lcmap_w(void) {
    uint32_t flags=A32(1); const uint8_t *in=APTR(2); int32_t n=(int32_t)A32(3),cap=(int32_t)A32(5); uint8_t *out=APTR(4);
    if ((flags!=0x100 && flags!=0x200) || !in || n==0 || n< -1 || cap<0 || (cap && !out)) { hle_set_last_error(87); RET(0,6); }
    size_t count=wide_count(in,n);
    if (!cap) RET(count,6);
    if ((size_t)cap<count) { hle_set_last_error(122); RET(0,6); }
    const uint16_t *table=flags==0x100?unicode_lower:unicode_upper;
    for (size_t i=0;i<count;i++) write_u16(out+2*i,table[read_u16(in+2*i)]);
    RET(count,6);
}
/* ANSI 分类和排序尚未恢复；遇到它们显式停止，避免西欧代码页破坏汉字尾字节。 */
static void string_type_pending(void) { hle_fatal("尚未实现 CP950 GetStringTypeA/ExA caller=%08X",g_cur_func); }
static void lcmap_pending(void) { hle_fatal("尚未实现 CP950 LCMapStringA/CompareStringA caller=%08X",g_cur_func); }
const win32hle_shim fy_locale_shims[]={
    {"GetACP",get_acp},{"GetOEMCP",get_acp},{"GetCPInfo",cp_info},
    {"IsValidCodePage",valid_page},{"IsDBCSLeadByte",lead_byte},{"IsDBCSLeadByteEx",lead_byte_ex},
    {"MultiByteToWideChar",mb_to_wide},{"WideCharToMultiByte",wide_to_mb},
    {"GetStringTypeW",string_type_w},{"LCMapStringW",lcmap_w},
    {"LCMapStringA",lcmap_pending},{"CompareStringA",lcmap_pending},{"GetStringTypeA",string_type_pending},{"GetStringTypeExA",string_type_pending},{0,0}
};
