/* SPDX-License-Identifier: GPL-3.0-only */
/* 使用 FreeType 生成原版 GGO_BITMAP 所需的单色字形；现代 GPU 字形图集属于独立的后续呈现层。 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include "win32hle.h"
#include "text_codec.h"

/* 原版仅在桌面 DC 上选择字体。固定诊断句柄不与其他 GDI 对象重叠。 */
#define FONT_BASE 0x0DC70000u
#define STOCK_FONT 0x0DC7FFFFu
#define FONT_COUNT 16
static FT_Library library;
static FT_Face latin_face, cjk_face;
static struct { unsigned height; uint32_t handle; } fonts[FONT_COUNT];
static uint32_t font_serial;
static uint32_t selected = STOCK_FONT;
static unsigned glyph_queries, glyph_copies, glyph_failures;
static int initialized;
extern int fy_font_dc_active(uint32_t dc);

/* 字体路径由用户明确提供，不静默依赖系统字体匹配或分发系统商业字体。 */
static int open_face(const char *key, const char *index_key, FT_Face *face) {
    const char *path=getenv(key), *index=getenv(index_key);
    char *end=NULL;
    long n=index ? strtol(index,&end,10) : 0;
    if (!path || !*path || n<0 || (index && (!*index || *end))) return 0;
    return !FT_New_Face(library,path,n,face) && !FT_Select_Charmap(*face,FT_ENCODING_UNICODE);
}
static void close_fonts(void) {
    if (latin_face) FT_Done_Face(latin_face);
    if (cjk_face) FT_Done_Face(cjk_face);
    if (library) FT_Done_FreeType(library);
}
static int init_fonts(void) {
    if (initialized) return 1;
    if (FT_Init_FreeType(&library)) return 0;
    atexit(close_fonts);
    if (!open_face("FY_FONT_CJK","FY_FONT_CJK_FACE",&cjk_face)) {
        fprintf(stderr,"[字体] 必须设置有效的 FY_FONT_CJK 和可选 FY_FONT_CJK_FACE\n"); return 0;
    }
    if (getenv("FY_FONT_LATIN") && !open_face("FY_FONT_LATIN","FY_FONT_LATIN_FACE",&latin_face)) return 0;
    FT_Int a,b,c; FT_Library_Version(library,&a,&b,&c);
    fprintf(stderr,"[字体] FreeType %d.%d.%d CJK=%s Latin=%s\n",a,b,c,cjk_face->family_name,latin_face?latin_face->family_name:cjk_face->family_name);
    initialized=1; return 1;
}
static int font_index(uint32_t h) {
    if (h<FONT_BASE || h>=STOCK_FONT) return -1;
    for (int i=0;i<FONT_COUNT;i++) if (fonts[i].handle==h) return i;
    return -1;
}
/* 删除正在选入 DC 的字体必须失败；返回 -1 让调用方继续查找其他对象类型。 */
int fy_font_delete(uint32_t h) {
    if (h<FONT_BASE || h>=STOCK_FONT) return -1;
    int i=font_index(h);
    if (i<0 || selected==h) return 0;
    fonts[i].handle=0; return 1;
}
void fy_font_dc_released(void) { selected=STOCK_FONT; }
static void create_font(void) {
    int32_t height=(int32_t)A32(0);
    /* 当前游戏实际请求正常字重、无旋转、自动宽度。其他样式不得伪装成已支持。 */
    if (!height || height < -256 || height > 256 || A32(1) || A32(2) || A32(3) || A32(4)!=400 || A32(5) || A32(6) || A32(7) || (A32(8)!=0 && A32(8)!=136))
        hle_fatal("未实现的字体样式 height=%d charset=%u",height,A32(8));
    if (!init_fonts()) hle_fatal("无法初始化用户指定的 Unicode 字体");
    /* 槽位按同时存活的字体计数。新句柄继续递增，旧句柄不会命中新字体或字形缓存。 */
    unsigned i=0;
    while (i<FONT_COUNT && fonts[i].handle) ++i;
    if (i==FONT_COUNT || font_serial>=STOCK_FONT-FONT_BASE) RET(0,14);
    fonts[i].height=(unsigned)(height<0?-height:height);
    fonts[i].handle=FONT_BASE+font_serial++;
    fprintf(stderr,"[字体] CreateFontA height=%d charset=%u handle=%08X\n",height,A32(8),fonts[i].handle);
    RET(fonts[i].handle,14);
}
static void select_object(void) {
    uint32_t h=A32(1), previous;
    extern int fy_bitmap_select(uint32_t dc,uint32_t h,uint32_t *previous);
    if (fy_bitmap_select(A32(0),h,&previous)) RET(previous,2);
    if (!fy_font_dc_active(A32(0))) hle_fatal("尚未支持字体选择的 DC");
    if (h!=STOCK_FONT && font_index(h)<0) RET(0,2);
    uint32_t old=selected; selected=h; RET(old,2);
}
/* Win32 MAT2 的 FIXED 为低16位小数、高16位有符号整数；Guest 按小端存储。 */
static FT_Fixed fixed32(uint32_t va) { return (FT_Fixed)(int32_t)MEM32(va); }
/* 原版两次调用先查询字节数再取位图；缓存最近一次的字形和变换，避免重复栅格化。 */
static struct { uint32_t font, code, mat[4], metrics[5], bytes; uint8_t *bits; int valid; } cache;
static int render_glyph(uint32_t code, uint32_t matva) {
    uint32_t mat[4]; for (unsigned i=0;i<4;i++) mat[i]=MEM32(matva+i*4);
    if (cache.valid && cache.font==selected && cache.code==code && !memcmp(cache.mat,mat,sizeof(mat))) return 1;
    cache.valid=0;
    int i=font_index(selected);
    if (i<0 || code>0xffff) return 0;
    uint8_t raw[2]={(uint8_t)(code>>8),(uint8_t)code}, wide[2]; size_t n=0;
    /* GetGlyphOutlineA 接收打包的双字节字符，高字节在前。只接受一个有效 Unicode 字符。 */
    if (fy_cp950_decode(raw+(code<=0xff),code<=0xff?1:2,FY_UTF16LE,wide,2,&n)!=FY_TEXT_OK || n!=2) return 0;
    uint32_t cp=wide[0]|((uint32_t)wide[1]<<8);
    FT_Face face=latin_face && FT_Get_Char_Index(latin_face,cp) ? latin_face : cjk_face;
    FT_UInt glyph=FT_Get_Char_Index(face,cp);
    if (!glyph) return 0;
    FT_Matrix m={fixed32(matva),fixed32(matva+8),fixed32(matva+4),fixed32(matva+12)};
    /* 当前只允许已观察到的正向缩放；限制尺寸以保护原版固定字形缓冲区。 */
    if (m.xy || m.yx || m.xx<=0 || m.yy<=0 || m.xx>4*65536L || m.yy>4*65536L) return 0;
    if (FT_Set_Pixel_Sizes(face,0,fonts[i].height)) return 0;
    FT_Set_Transform(face,&m,NULL);
    if (FT_Load_Glyph(face,glyph,FT_LOAD_NO_BITMAP|FT_LOAD_TARGET_MONO) || FT_Render_Glyph(face->glyph,FT_RENDER_MODE_MONO)) return 0;
    FT_GlyphSlot s=face->glyph; FT_Bitmap *b=&s->bitmap;
    if (b->width>1024 || b->rows>1024 || (b->width && b->rows && (b->pixel_mode!=FT_PIXEL_MODE_MONO || b->pitch<0 || (unsigned)b->pitch<(b->width+7)/8))) return 0;
    uint32_t pitch=((b->width+31)/32)*4, bytes=pitch*b->rows;
    uint8_t *bits=bytes?calloc(1,bytes):NULL;
    if (bytes && !bits) return 0;
    /* GGO_BITMAP 每行 DWORD 对齐、最高位在左、从上到下。FreeType 行跨度可能不同；当前栅格器正向行，异常布局显式拒绝。 */
    unsigned copy=(b->width+7)/8;
    for (unsigned y=0;bytes && y<b->rows;y++) {
        const uint8_t *row=b->buffer+y*(size_t)b->pitch;
        memcpy(bits+y*pitch,row,copy);
        if (copy && b->width%8) bits[y*pitch+copy-1]&=(uint8_t)(0xffu<<(8-b->width%8));
    }
    free(cache.bits); cache.bits=bits; cache.bytes=bytes; cache.font=selected; cache.code=code;
    memcpy(cache.mat,mat,sizeof(mat));
    cache.metrics[0]=b->width; cache.metrics[1]=b->rows;
    cache.metrics[2]=(uint32_t)s->bitmap_left; cache.metrics[3]=(uint32_t)s->bitmap_top;
    cache.metrics[4]=(uint16_t)(s->advance.x/64)|((uint32_t)(uint16_t)(s->advance.y/64)<<16);
    cache.valid=1; return 1;
}
static void get_glyph(void) {
    uint32_t metrics=A32(3), size=A32(4), buffer=A32(5), mat=A32(6);
    if (!fy_font_dc_active(A32(0)) || A32(2)!=1 || !metrics || !mat) hle_fatal("未支持的 GetGlyphOutlineA 参数");
    if (!render_glyph(A32(1),mat) || (size && (!buffer || size<cache.bytes))) {
        ++glyph_failures; fprintf(stderr,"[字形拒绝] code=%04X size=%u caller=%08X\n",A32(1),size,g_cur_func); RET(UINT32_MAX,7);
    }
    memcpy(hle_ptr(metrics),cache.metrics,20);
    if (size && cache.bytes) { memcpy(hle_ptr(buffer),cache.bits,cache.bytes); ++glyph_copies; }
    else if (!size) ++glyph_queries;
    if (glyph_copies && glyph_copies%32==0 && size && cache.bytes) fprintf(stderr,"[字形] 查询=%u 位图复制=%u 失败=%u\n",glyph_queries,glyph_copies,glyph_failures);
    RET(cache.bytes,7);
}
const win32hle_shim fy_font_shims[]={ {"CreateFontA",create_font},{"SelectObject",select_object},{"GetGlyphOutlineA",get_glyph},{0,0} };

/* 通过实际 Guest ABI 检查查询/读取、CP950 扩展字符、行填充、错误返回及对象生命周期。 */
int fy_font_probe_test(void) {
    uint32_t mark=hle_scratch_mark(), name=hle_scratch_copy("Times New Roman",16), zero=0;
    uint32_t dc=hle_call_guest(hle_resolve("GetDC"),1,&zero);
    uint32_t args[]={32,0,0,0,400,0,0,0,0,0,0,2,0,name};
    uint32_t font=hle_call_guest(hle_resolve("CreateFontA"),14,args), sel[]={dc,font};
    uint32_t old=hle_call_guest(hle_resolve("SelectObject"),2,sel);
    uint32_t mat=hle_scratch(16), metrics=hle_scratch(24), bitmap=hle_scratch(260);
    MEM32(mat)=MEM32(mat+12)=32768; MEM32(metrics+20)=0x12345678;
    int ok=font && old==STOCK_FONT && !hle_call_guest(hle_resolve("DeleteObject"),1,&font);
    const uint32_t chars[]={'A',0xf9d7,0xf9d8};
    for (unsigned i=0;i<3;i++) {
        uint32_t a[]={dc,chars[i],1,metrics,0,0,mat};
        uint32_t count=hle_call_guest(hle_resolve("GetGlyphOutlineA"),7,a);
        if (!count || count>256) { ok=0; continue; }
        uint32_t w=MEM32(metrics), h=MEM32(metrics+4), pitch=((w+31)/32)*4;
        ok &= w>0 && h>0 && count==pitch*h && MEM32(metrics+20)==0x12345678;
        memset(hle_ptr(bitmap),0xcc,260); a[4]=count-1; a[5]=bitmap;
        ok &= hle_call_guest(hle_resolve("GetGlyphOutlineA"),7,a)==UINT32_MAX && MEM8(bitmap)==0xcc;
        a[4]=count;
        ok &= hle_call_guest(hle_resolve("GetGlyphOutlineA"),7,a)==count && MEM8(bitmap+count)==0xcc;
        unsigned ink=0;
        for (unsigned y=0;y<h;y++) {
            for (unsigned x=0;x<w;x++) ink+=!!(MEM8(bitmap+y*pitch+x/8)&(0x80>>(x%8)));
            for (unsigned x=w;x<pitch*8;x++) ok &= !(MEM8(bitmap+y*pitch+x/8)&(0x80>>(x%8)));
        }
        ok &= ink>0;
        fprintf(stderr,"[字形回归] CP950=%04X 尺寸=%ux%u 字节=%u 着墨=%u\n",chars[i],w,h,count,ink);
    }
    sel[1]=old; ok &= hle_call_guest(hle_resolve("SelectObject"),2,sel)==font;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&font)==1;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&font)==0;
    /* 菜单重建字体远超同时存活上限。验证释放后能继续创建并拒绝过期句柄。 */
    for (unsigned i=0;i<2*FONT_COUNT;i++) {
        uint32_t next=hle_call_guest(hle_resolve("CreateFontA"),14,args);
        ok &= next && next!=font && hle_call_guest(hle_resolve("DeleteObject"),1,&font)==0;
        ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&next)==1;
    }
    uint32_t release[]={0,dc}; ok &= hle_call_guest(hle_resolve("ReleaseDC"),2,release)==1;
    hle_scratch_release(mark);
    fprintf(stderr,"[字体 Guest ABI] %s\n",ok?"通过":"失败"); return ok?0:1;
}
