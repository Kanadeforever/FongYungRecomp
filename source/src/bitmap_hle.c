/* SPDX-License-Identifier: GPL-3.0-only */
/* 原版 LBI 解码器直接写入 DIB 内存。本模块仅恢复所需的位图存储及查询，
 * 不引入整套 GDI 渲染器；保留原始调色板及行方向，供后续 SDL 转换使用。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include <SDL3/SDL.h>
extern SDL_Surface *fy_scratch_dc_surface(uint32_t dc);
extern int fy_font_dc_active(uint32_t dc);
#define BITMAP_BASE 0x0DCA0000u
#define BITMAP_LIMIT 4096u
static struct {
    uint32_t handle, width, height, pitch, bpp;
    int32_t signed_height;
    bool pending_delete;
    uint8_t *pixels;
    uint32_t header[10], palette[256], colors;
} bitmaps[BITMAP_LIMIT];
static uint32_t serial;
/* 内存 DC 只选择位图，与桌面字体 DC 及 DirectDraw 表面 DC 分离。 */
#define MEM_DC_BASE 0x0DCB0000u
#define STOCK_BITMAP 0x0DCBFFFFu
static struct { uint32_t handle, bitmap, stretch; } memory_dcs[64];
static uint32_t dc_serial;
static int find_bitmap(uint32_t h);
static int memory_dc_index(uint32_t h) {
    if (h<=MEM_DC_BASE || h>=STOCK_BITMAP) return -1;
    for (unsigned i=0;i<64;i++) if (memory_dcs[i].handle==h) return (int)i;
    return -1;
}
/* 返回是否为本模块处理的 DC；字体选择入口据此保留原有字体路径。 */
int fy_bitmap_select(uint32_t dc,uint32_t h,uint32_t *previous) {
    int i=memory_dc_index(dc);
    if (i<0) return 0;
    *previous=0;
    if (h!=STOCK_BITMAP && find_bitmap(h)<0) return 1;
    /* 位图不能同时选进两个 DC。 */
    if (h!=STOCK_BITMAP) for (unsigned j=0;j<64;j++)
        if ((int)j!=i && memory_dcs[j].handle && memory_dcs[j].bitmap==h) return 1;
    *previous=memory_dcs[i].bitmap; memory_dcs[i].bitmap=h; return 1;
}

/* 句柄与槽位独立；重用已释放槽位不会让旧句柄重新有效。 */
static int find_bitmap(uint32_t h) {
    if (h<=BITMAP_BASE || h>BITMAP_BASE+serial) return -1;
    for (unsigned i=0;i<BITMAP_LIMIT;i++) if (bitmaps[i].handle==h) return (int)i;
    return -1;
}
int fy_bitmap_delete(uint32_t h) {
    /* 原版使用 DeleteObject 释放内存 DC。兼容该历史 Win32 行为，
     * 与 DeleteDC 一样解除选中关系，但不释放选中的位图。 */
    if (h>MEM_DC_BASE && h<STOCK_BITMAP) {
        int dc=memory_dc_index(h);
        if (dc<0) return 0;
        memset(&memory_dcs[dc],0,sizeof(memory_dcs[dc])); return 1;
    }
    if (h<=BITMAP_BASE || h>BITMAP_BASE+serial) return -1;
    int i=find_bitmap(h);
    if (i<0) return 0;
    for (unsigned j=0;j<64;j++) if (memory_dcs[j].handle && memory_dcs[j].bitmap==h) {
        /* 存档缩略图在删除 DC 前先请求释放；等到不再选中再回收。 */
        if (g_cur_func==0x0049AAD0) bitmaps[i].pending_delete=true;
        return 0;
    }
    hle_free(bitmaps[i].pixels);
    memset(&bitmaps[i],0,sizeof(bitmaps[i]));
    return 1;
}
/* BITMAPINFOHEADER 固定40字节；当前原版 LBI 只生成 BI_RGB 的8/24位 DIB。
 * DWORD 行距按实际尺寸计算，不信任文件声明的 biSizeImage。 */
static void create_dib(void) {
    uint32_t va=A32(1), *out=APTR(3);
    if (out) *out=0;
    if (!out || !va || (A32(0) && !fy_font_dc_active(A32(0)) && memory_dc_index(A32(0))<0) || A32(2) || A32(4) || A32(5)) {
        hle_set_last_error(87); RET(0,6);
    }
    int32_t w=(int32_t)MEM32(va+4), h=(int32_t)MEM32(va+8);
    uint32_t bpp=MEM16(va+14), colors=MEM32(va+32);
    if (MEM32(va)!=40 || MEM16(va+12)!=1 || MEM32(va+16)!=0 || (bpp!=8 && bpp!=24 && bpp!=32) || w<=0 || w>16384 || !h || h>16384 || h<-16384 || colors>256 || (bpp!=8 && colors)) {
        hle_fatal("未支持的 DIB header=%u w=%d h=%d bpp=%u compression=%u colors=%u",MEM32(va),w,h,bpp,MEM32(va+16),colors);
    }
    uint32_t height=(uint32_t)(h<0?-h:h), pitch=((uint32_t)w*bpp+31u)/32u*4u;
    uint64_t size=(uint64_t)pitch*height;
    if (size>64u*1024u*1024u || serial>=0xFFFFu) { hle_set_last_error(8); RET(0,6); }
    unsigned i=0; while (i<BITMAP_LIMIT && bitmaps[i].handle) ++i;
    if (i==BITMAP_LIMIT) { hle_set_last_error(8); RET(0,6); }
    uint8_t *pixels=hle_alloc((uint32_t)size);
    if (!pixels) { hle_set_last_error(8); RET(0,6); }
    bitmaps[i].pixels=pixels; bitmaps[i].width=(uint32_t)w; bitmaps[i].height=height;
    bitmaps[i].signed_height=h; bitmaps[i].pitch=pitch; bitmaps[i].bpp=bpp;
    memcpy(bitmaps[i].header,hle_ptr(va),40);
    if (bpp==8) {
        bitmaps[i].colors=colors?colors:256;
        memcpy(bitmaps[i].palette,hle_ptr(va+40),4u*bitmaps[i].colors);
    }
    bitmaps[i].handle=BITMAP_BASE+(++serial); *out=hle_va(pixels);
    fprintf(stderr,"[DIB] %dx%d %u bpp pitch=%u bytes=%llu handle=%08X pixels=%08X\n",w,h,bpp,pitch,(unsigned long long)size,bitmaps[i].handle,*out);
    RET(bitmaps[i].handle,6);
}
/* 存档界面通过 LR_LOADFROMFILE | LR_CREATEDIBSECTION 请求原尺寸缩略图。
 * 路径交给原版的虚拟文件系统解析；缺图仅返回空句柄，不中断存档列表。 */
static void load_image(void) {
    char path[1024];
    if (A32(0) || A32(1)<65536 || A32(2) || A32(3) || A32(4) || A32(5)!=0x2010 ||
        !hle_host_path(APTR(1),path,sizeof(path))) { hle_set_last_error(87); RET(0,6); }
    SDL_Surface *image=SDL_LoadBMP(path);
    if (!image) { hle_set_last_error(2); RET(0,6); }
    int w=image->w,h=image->h;
    if (w<=0 || h<=0 || w>16384 || h>16384) { SDL_DestroySurface(image); RET(0,6); }
    /* 复用现有位图句柄、行距及释放逻辑。正高度 DIB 第一行是图像底部。 */
    uint32_t *header=hle_alloc(44);
    if (!header) { SDL_DestroySurface(image); RET(0,6); }
    memset(header,0,44);
    header[0]=40; header[1]=w; header[2]=h; header[3]=(24u<<16)|1;
    uint32_t args[]={0,hle_va(header),0,hle_va(header+10),0,0};
    uint32_t handle=hle_call_guest(hle_resolve("CreateDIBSection"),6,args);
    hle_free(header);
    int i=find_bitmap(handle);
    if (i>=0) {
        if (!SDL_FlipSurface(image,SDL_FLIP_VERTICAL) ||
            !SDL_ConvertPixels(w,h,image->format,image->pixels,image->pitch,
                               SDL_PIXELFORMAT_BGR24,bitmaps[i].pixels,bitmaps[i].pitch)) {
            fy_bitmap_delete(handle);
            handle=0;
        } else fprintf(stderr,"[存档缩略图] %s %dx%d\n",path,w,h);
    }
    SDL_DestroySurface(image);
    RET(handle,6);
}
/* BITMAP32 的布局为24字节。DIBSECTION32 为84字节，包含原始头及三掩码；
 * BI_RGB 不使用掩码，且本模块只分配匿名内存，不返回文件映射句柄。 */
static void get_object(void) {
    int i=find_bitmap(A32(0)); uint32_t n=A32(1), va=A32(2);
    if (i<0) { hle_set_last_error(6); RET(0,3); }
    if (!va) RET(24,3);
    if (n<24) RET(0,3);
    uint32_t bytes=n>=84?84:24;
    memset(hle_ptr(va),0,bytes);
    MEM32(va+4)=bitmaps[i].width; MEM32(va+8)=bitmaps[i].height;
    MEM32(va+12)=bitmaps[i].pitch; MEM16(va+16)=1; MEM16(va+18)=bitmaps[i].bpp;
    MEM32(va+20)=hle_va(bitmaps[i].pixels);
    if (bytes==84) memcpy(hle_ptr(va+24),bitmaps[i].header,40);
    RET(bytes,3);
}
/* 内存 DC 使用独立句柄，仅接受已知桌面、表面 DC 或 NULL。 */
static void create_dc(void) {
    uint32_t source=A32(0);
    if (source && memory_dc_index(source)<0 && !fy_font_dc_active(source)) {
        SDL_Surface *surface=fy_scratch_dc_surface(source);
        if (!surface) RET(0,1);
        SDL_DestroySurface(surface);
    }
    if (dc_serial>=0xfffeu) RET(0,1);
    for (unsigned i=0;i<64;i++) if (!memory_dcs[i].handle) {
        memory_dcs[i].handle=MEM_DC_BASE+(++dc_serial); memory_dcs[i].bitmap=STOCK_BITMAP;
        RET(memory_dcs[i].handle,1);
    }
    RET(0,1);
}
static void delete_dc(void) {
    int i=memory_dc_index(A32(0)); if (i<0) RET(0,1);
    uint32_t bitmap=memory_dcs[i].bitmap;
    int index=find_bitmap(bitmap);
    memset(&memory_dcs[i],0,sizeof(memory_dcs[i]));
    if (index>=0 && bitmaps[index].pending_delete) fy_bitmap_delete(bitmap);
    RET(1,1);
}
/* 从 DIB 生成临时 SDL 表面。Windows 正高度位图按底行优先存储，
 * SDL 按顶行优先，因此这里按行复制并保留原有调色板；颜色转换交给 SDL。 */
static SDL_Surface *bitmap_surface(int i) {
    SDL_PixelFormat format=bitmaps[i].bpp==8?SDL_PIXELFORMAT_INDEX8:bitmaps[i].bpp==24?SDL_PIXELFORMAT_BGR24:SDL_PIXELFORMAT_XRGB8888;
    SDL_Surface *s=SDL_CreateSurface((int)bitmaps[i].width,(int)bitmaps[i].height,format);
    if (!s) return NULL;
    if (bitmaps[i].bpp==8) {
        SDL_Palette *palette=SDL_CreateSurfacePalette(s);
        SDL_Color colors[256];
        for (unsigned k=0;k<256;k++) {
            uint32_t c=bitmaps[i].palette[k]; colors[k]=(SDL_Color){(uint8_t)(c>>16),(uint8_t)(c>>8),(uint8_t)c,255};
        }
        if (!palette || !SDL_SetPaletteColors(palette,colors,0,256)) { SDL_DestroySurface(s); return NULL; }
    }
    if (!SDL_SetSurfaceBlendMode(s,SDL_BLENDMODE_NONE)) { SDL_DestroySurface(s); return NULL; }
    for (uint32_t y=0;y<bitmaps[i].height;y++) {
        uint32_t row=bitmaps[i].signed_height>0?bitmaps[i].height-1-y:y;
        memcpy((uint8_t*)s->pixels+y*(size_t)s->pitch,bitmaps[i].pixels+row*(size_t)bitmaps[i].pitch,bitmaps[i].width*(bitmaps[i].bpp/8));
    }
    return s;
}
/* 只实现已到达的 SRCCOPY：从选中 DIB 的内存 DC 到 RGB565 离屏表面。
 * 其他 ROP 不返回虚假成功。SDL 负责格式转换，不涉及 GPU 同步。 */
static void bit_blt(void) {
    int dc=memory_dc_index(A32(5));
    int i=dc<0?-1:find_bitmap(memory_dcs[dc].bitmap);
    if (i<0 || A32(8)!=0x00cc0020u) hle_fatal("未支持的 BitBlt 源或 ROP=%08X",A32(8));
    int w=(int32_t)A32(3),h=(int32_t)A32(4),x=(int32_t)A32(6),y=(int32_t)A32(7);
    if (w<=0 || h<=0 || x<0 || y<0 || (uint64_t)x+w>bitmaps[i].width || (uint64_t)y+h>bitmaps[i].height) RET(0,9);
    SDL_Surface *dst=fy_scratch_dc_surface(A32(0));
    if (!dst) hle_fatal("BitBlt 尚未支持此目标 DC=%08X",A32(0));
    SDL_Surface *src=bitmap_surface(i);
    SDL_Rect from={x,y,w,h},to={(int32_t)A32(1),(int32_t)A32(2),w,h};
    int ok=src && SDL_BlitSurface(src,&from,dst,&to);
    if (ok) fprintf(stderr,"[DIB Blt] %dx%d %u bpp -> RGB565（SDL 转换）\n",w,h,bitmaps[i].bpp);
    SDL_DestroySurface(src); SDL_DestroySurface(dst); RET(ok,9);
}
/* 游戏把完整截图和缩略图分别选入两个内存 DC，要求 HALFTONE 缩小。 */
static void stretch_mode(void) {
    int dc=memory_dc_index(A32(0));
    if (dc<0 || A32(1)!=4) RET(0,2);
    uint32_t old=memory_dcs[dc].stretch;
    memory_dcs[dc].stretch=4;
    RET(old?old:1,2);
}
static void stretch_blt(void) {
    int a=memory_dc_index(A32(5)),b=memory_dc_index(A32(0));
    if (a<0 || b<0 || A32(10)!=0xcc0020 || A32(1) || A32(2) || A32(6) || A32(7)) RET(0,11);
    int src=find_bitmap(memory_dcs[a].bitmap),dst=find_bitmap(memory_dcs[b].bitmap);
    if (src<0 || dst<0 || bitmaps[src].bpp!=24 || bitmaps[dst].bpp!=24 ||
        A32(3)!=bitmaps[dst].width || A32(4)!=bitmaps[dst].height ||
        A32(8)!=bitmaps[src].width || A32(9)!=bitmaps[src].height) RET(0,11);
    /* 两张位图均为底行优先，直接按相同方向缩放，避免缩略图上下颠倒。 */
    SDL_Surface *from=SDL_CreateSurfaceFrom(A32(8),A32(9),SDL_PIXELFORMAT_BGR24,bitmaps[src].pixels,bitmaps[src].pitch);
    SDL_Surface *to=SDL_CreateSurfaceFrom(A32(3),A32(4),SDL_PIXELFORMAT_BGR24,bitmaps[dst].pixels,bitmaps[dst].pitch);
    int ok=from && to && SDL_BlitSurfaceScaled(from,NULL,to,NULL,memory_dcs[b].stretch==4?SDL_SCALEMODE_LINEAR:SDL_SCALEMODE_NEAREST);
    SDL_DestroySurface(from); SDL_DestroySurface(to);
    RET(ok,11);
}
static void bitmap_bits(void) {
    int i=find_bitmap(A32(0));
    if (i<0 || !A32(2)) RET(0,3);
    uint32_t n=bitmaps[i].pitch*bitmaps[i].height;
    if (n>A32(1)) n=A32(1);
    /* 保存函数按顶行优先消费 GetBitmapBits；正高度 DIB 内存的第一行是底行。 */
    uint8_t *out=APTR(2);
    uint32_t pitch=bitmaps[i].pitch;
    for (uint32_t offset=0;offset<n;offset+=pitch) {
        uint32_t row=offset/pitch;
        if (bitmaps[i].signed_height>0) row=bitmaps[i].height-1-row;
        memcpy(out+offset,bitmaps[i].pixels+row*pitch,n-offset<pitch?n-offset:pitch);
    }
    RET(n,3);
}
const win32hle_shim fy_bitmap_shims[]={{"SetStretchBltMode",stretch_mode},{"StretchBlt",stretch_blt},
    {"GetBitmapBits",bitmap_bits},{"LoadImageA",load_image},{"CreateDIBSection",create_dib},{"GetObjectA",get_object},{"CreateCompatibleDC",create_dc},{"DeleteDC",delete_dc},{"BitBlt",bit_blt},{0,0}};
/* 用自造的奇数宽度索引位图验证32位 ABI、行距、调色板存储和句柄失效。 */
int fy_bitmap_test(void) {
    uint8_t *buf=hle_alloc(1200); uint32_t v=hle_va(buf), out=v+1100;
    MEM32(v)=40; MEM32(v+4)=3; MEM32(v+8)=2; MEM16(v+12)=1; MEM16(v+14)=8;
    MEM32(v+40+4)=0x0000ff00;
    uint32_t a[]={0,v,0,out,0,0}; uint32_t h=hle_call_guest(hle_resolve("CreateDIBSection"),6,a);
    uint32_t b[]={h,84,v+1104}; int i=find_bitmap(h);
    int ok=h && i>=0 && MEM32(out) && hle_call_guest(hle_resolve("GetObjectA"),3,b)==84;
    if (ok) {
        ok=MEM32(v+1116)==4 && MEM32(v+1124)==MEM32(out) && bitmaps[i].palette[1]==0x0000ff00;
        MEM8(MEM32(out)+7)=123; ok &= bitmaps[i].pixels[7]==123;
        /* 正高度底行优先：底行索引0、顶行索引1，转换后顶行应为绿色。 */
        MEM8(MEM32(out)+4)=1;
        SDL_Surface *src=bitmap_surface(i), *dst=SDL_CreateSurface(3,2,SDL_PIXELFORMAT_RGB565);
        ok &= src && dst && SDL_BlitSurface(src,NULL,dst,NULL);
        if (src && dst) ok &= ((uint16_t*)dst->pixels)[0]==0x07e0 && *(uint16_t*)((uint8_t*)dst->pixels+dst->pitch)==0;
        SDL_DestroySurface(src); SDL_DestroySurface(dst);
    }
    uint32_t zero=0,dc=hle_call_guest(hle_resolve("CreateCompatibleDC"),1,&zero),sel[]={dc,h};
    ok &= dc && hle_call_guest(hle_resolve("SelectObject"),2,sel)==STOCK_BITMAP;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&h)==0;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&dc)==1;
    ok &= hle_call_guest(hle_resolve("DeleteDC"),1,&dc)==0;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&h)==1;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&h)==0;
    ok &= hle_call_guest(hle_resolve("GetObjectA"),3,b)==0;
    hle_free(buf); fprintf(stderr,"[DIB Guest ABI] %s\n",ok?"通过":"失败"); return !ok;
}
