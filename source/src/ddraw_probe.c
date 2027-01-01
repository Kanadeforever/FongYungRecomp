/* SPDX-License-Identifier: GPL-3.0-only */
/* 仅用于无界面启动诊断的 DirectDraw ABI。设备描述是明确的测试夹具，
 * 不代表实际 GPU 能力；未实现的渲染方法必须终止，不能返回虚假的渲染成功。 */
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win32hle.h"
#include "gpu_targets.h"
#include "gpu_sprite.h"
#include "gpu_scene.h"
extern int fy_gpu_boot_enabled;
/* 双击开发版只记录里程碑和异常。命令行诊断仍能保留逐笔绘制数据。 */
bool fy_draw_trace=true;
#define DRAW_TRACE(...) do { if (fy_draw_trace) fprintf(stderr,__VA_ARGS__); } while (0)
extern SDL_Window *fy_desktop_window(void);

#define E_POINTER 0x80004003u
#define E_NOINTERFACE 0x80004002u
#define E_INVALIDARG 0x80070057u
#define E_OUTOFMEMORY 0x8007000eu
#define E_NOTIMPL 0x80004001u
/* DirectDraw FACDD=0x876，INVALIDRECT 的代码为150。 */
#define DDERR_INVALIDRECT 0x88760096u
/* Direct3D6 场景状态错误码采用相同的 FACDD。 */
#define D3DERR_SCENE_IN_SCENE 0x887602F8u
#define D3DERR_SCENE_NOT_IN_SCENE 0x887602F9u
#define CAPS_SIZE 0x17cu
#define DD_SLOTS 23u
#define DD4_SLOTS 28u

/* Guest 对象只保存32位虚表地址；引用计数及对象身份由64位宿主管理。
 * 同一对象的三个接口共用计数，避免 QueryInterface 后提前销毁。 */
typedef struct {
    uint32_t *views;
    uint32_t refs;
    uint32_t hwnd, cooperative_flags; /* 原版窗口与协作模式；不改变真实桌面。 */
    uint32_t mode_w, mode_h, mode_bits, mode_masks[3]; /* Guest 虚拟全屏模式。 */
} DrawObject;
static DrawObject objects[16];
/* 第三个接口为 IDirect3D3，与 DirectDraw 共用 COM 身份及引用计数。 */
static uint32_t tables[3];
static const uint8_t iid_d3d3[16]={0x40,0x32,0x22,0xbb,0x2b,0xe7,0xd0,0x11,0xa9,0xb4,0,0xaa,0,0xc0,0x99,0x3e};
static const uint8_t iid_hal[16]={0xe0,0x3d,0xe6,0x84,0xaa,0x46,0xcf,0x11,0x81,0x6f,0,0,0xc0,0x20,0x15,0x6e};
static const uint8_t iid_device3[16]={0x60,0x3b,0xab,0xb0,0xd7,0x33,0xd1,0x11,0xa9,0x81,0,0xc0,0x4f,0xd7,0xb1,0x74};
static const uint8_t iid_unknown[16]={0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
static const uint8_t iid_dd[16]={0x80,0xdb,0x14,0x6c,0x33,0xa7,0xce,0x11,0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60};
static const uint8_t iid_dd4[16]={0x9a,0x50,0x59,0x9c,0xbd,0x39,0xd1,0x11,0x8c,0x4a,0,0xc0,0x4f,0xd9,0x30,0xc5};

static DrawObject *lookup(uint32_t va) {
    for (unsigned i=0;i<16;i++)
        if (objects[i].refs && (va==hle_va(objects[i].views) || va==hle_va(objects[i].views+1) || va==hle_va(objects[i].views+2))) return &objects[i];
    hle_fatal("DirectDraw 无效对象 VA=%08X",va);
    return NULL;
}
static void query(void) {
    DrawObject *o=lookup(A32(0));
    uint32_t *out=APTR(2); const uint8_t *iid=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (!iid) RET(E_POINTER,3);
    unsigned view;
    if (!memcmp(iid,iid_unknown,16) || !memcmp(iid,iid_dd,16)) view=0;
    else if (!memcmp(iid,iid_dd4,16)) view=1;
    else if (!memcmp(iid,iid_d3d3,16)) view=2;
    else {
        fprintf(stderr,"[DirectDraw] 未支持 IID=");
        for (unsigned j=0;j<16;j++) fprintf(stderr,"%02X",iid[j]);
        fprintf(stderr," caller=%08X\n",g_cur_func); RET(E_NOINTERFACE,3);
    }
    ++o->refs;
    *out=hle_va(o->views+view);
    RET(0,3);
}
static void addref(void) { DrawObject *o=lookup(A32(0)); ++o->refs; RET(o->refs,1); }
static uint32_t draw_release(DrawObject *o) {
    uint32_t refs=--o->refs;
    if (!refs) { hle_free(o->views); o->views=NULL; }
    return refs;
}
static void release(void) { uint32_t refs=draw_release(lookup(A32(0))); RET(refs,1); }
/* DDCAPS 的旧式32位布局在两个真实枚举回调缓冲区中均为0x17c字节。
 * 只提供当前回调读取的 dwCaps 的 DDCAPS_3D 位；其余能力不做承诺。 */
static void get_caps(void) {
    lookup(A32(0));
    uint32_t *hw=APTR(1), *sw=APTR(2);
    if ((!hw && !sw) || (hw && hw[0]!=CAPS_SIZE) || (sw && sw[0]!=CAPS_SIZE)) RET(E_INVALIDARG,3);
    if (hw) { memset(hw,0,CAPS_SIZE); hw[0]=CAPS_SIZE; hw[1]=1; }
    if (sw) { memset(sw,0,CAPS_SIZE); sw[0]=CAPS_SIZE; }
    fprintf(stderr,"[图形诊断] GetCaps：测试夹具，非真实 GPU 能力\n");
    RET(0,3);
}
int fy_window_extent(uint32_t hwnd, int *w, int *h);
int fy_display_mode(int *w, int *h, uint32_t *bits, uint32_t masks[3]);
/* 描述的字节布局与宿主指针宽度无关；复用于查询与枚举回调。 */
static void fill_mode(uint32_t desc[31], uint32_t w, uint32_t h, uint32_t bits, const uint32_t masks[3]) {
    memset(desc,0,124); desc[0]=124; desc[1]=0x100eu; /* WIDTH|HEIGHT|PITCH|PIXELFORMAT */
    desc[2]=h; desc[3]=w; desc[4]=(w*(bits/8u)+3u)&~3u;
    desc[18]=32; desc[19]=0x40; /* DDPF_RGB */
    desc[21]=bits; desc[22]=masks[0]; desc[23]=masks[1]; desc[24]=masks[2];
}
/* DDSURFACEDESC2 固定为124字节，像素格式从0x48开始；不要使用64位宿主的旧 DirectX 结构。
 * 由 SDL 诊断显示模式提供宽、高、像素存储位数和 RGB 掩码，未查询的字段保持零。 */
static void get_display_mode(void) {
    DrawObject *o=lookup(A32(0));
    uint32_t *desc=APTR(1), bits, masks[3]; int w,h;
    if (!desc || A32(0)!=hle_va(o->views+1) || desc[0]!=124) RET(E_INVALIDARG,2);
    if (o->mode_w) {
        w=(int)o->mode_w; h=(int)o->mode_h; bits=o->mode_bits;
        memcpy(masks,o->mode_masks,sizeof(masks));
    } else if (!fy_display_mode(&w,&h,&bits,masks)) hle_fatal("无法读取 SDL 诊断显示模式");
    fill_mode(desc,(uint32_t)w,(uint32_t)h,bits,masks);
    fprintf(stderr,"[图形诊断] SDL 诊断显示模式 %dx%d %u 位 RGB=%08X/%08X/%08X\n",w,h,bits,masks[0],masks[1],masks[2]);
    RET(0,2);
}
/* 枚举当前诊断桌面以及原版640×480 RGB565逻辑模式。后者是虚拟 Guest 模式，
 * 不要求现代显示器实际支持16位全屏；以后由 SDL_GPU 独立决定内部渲染尺寸。
 * 游戏的真实回调自行写入表，宿主不直接伪造游戏记录。 */
static const uint32_t rgb565[3]={0xf800,0x07e0,0x001f};
static void enum_display_modes(void) {
    DrawObject *o=lookup(A32(0)); uint32_t cb=A32(4), ctx=A32(3), masks[3], bits; int w,h;
    if (A32(0)!=hle_va(o->views+1) || A32(1) || A32(2) || !cb || !recomp_lookup(cb)) RET(E_INVALIDARG,5);
    if (!fy_display_mode(&w,&h,&bits,masks)) hle_fatal("无法读取 SDL 诊断显示模式");
    uint32_t mark=hle_scratch_mark(), va=hle_scratch(124), *desc=hle_ptr(va);
    uint32_t args[]={va,ctx};
    fill_mode(desc,640,480,16,rgb565);
    uint32_t result=hle_call_guest(cb,2,args); unsigned count=1;
    if (result && (w!=640 || h!=480 || bits!=16 || memcmp(masks,rgb565,sizeof(masks)))) {
        fill_mode(desc,(uint32_t)w,(uint32_t)h,bits,masks);
        hle_call_guest(cb,2,args); ++count;
    }
    hle_scratch_release(mark);
    fprintf(stderr,"[图形诊断] EnumDisplayModes 回调=%08X 数量=%u（包含虚拟 RGB565 模式）\n",cb,count);
    RET(0,5);
}
/* 仅支持当前已确认的 NORMAL 或 FULLSCREEN|EXCLUSIVE，并保留 FPUSETUP 标志。
 * 窗口必须存在；这里登记协作状态，
 * 不接管系统全屏、不改变实际浮点控制字，也不宣称 GPU 已初始化。 */
static void set_cooperative_level(void) {
    DrawObject *o=lookup(A32(0)); uint32_t hwnd=A32(1), flags=A32(2); int w,h;
    if ((flags!=8 && flags!=0x808 && flags!=0x811) || !fy_window_extent(hwnd,&w,&h)) RET(E_INVALIDARG,3);
    o->hwnd=hwnd; o->cooperative_flags=flags;
    fprintf(stderr,"[图形诊断] SetCooperativeLevel HWND=%08X flags=%08X 客户区=%dx%d\n",hwnd,flags,w,h);
    RET(0,3);
}
/* 独立登记 Guest 请求的逻辑模式，不切换宿主显示器或降低 SDL_GPU 渲染分辨率。
 * 当前仅验证实际观察到的全屏模式；不声称完整支持其他刷新率与显示模式。 */
static void restore_display_mode(void) {
    /* 宿主从未切换显示器模式。清空虚拟模式后，查询会重新返回桌面参数。 */
    DrawObject *o=lookup(A32(0));
    o->mode_w=o->mode_h=o->mode_bits=0;
    memset(o->mode_masks,0,sizeof(o->mode_masks));
    RET(0,1);
}
static void set_display_mode(void) {
    DrawObject *o=lookup(A32(0)); uint32_t w=A32(1), h=A32(2), bits=A32(3);
    if (A32(0)!=hle_va(o->views+1) || o->cooperative_flags!=0x811 || A32(4) || A32(5)) RET(E_INVALIDARG,6);
    uint32_t masks[3], desktop_bits; int dw,dh;
    if (w==640 && h==480 && bits==16) memcpy(masks,rgb565,sizeof(masks));
    else if (!fy_display_mode(&dw,&dh,&desktop_bits,masks) || w!=(uint32_t)dw || h!=(uint32_t)dh || bits!=desktop_bits) RET(E_INVALIDARG,6);
    o->mode_w=w; o->mode_h=h; o->mode_bits=bits; memcpy(o->mode_masks,masks,sizeof(masks));
    fprintf(stderr,"[图形诊断] SetDisplayMode Guest=%ux%u %u 位（不切换宿主显示模式）\n",w,h,bits);
    RET(0,6);
}
/* 主渲染链包含一组全屏主表面及一个附属后缓冲。
 * 两个 Guest 句柄各自计数，前表面持有后表面的初始引用；
 * 所有表面（包括独立测色表面）销毁后才释放实际 GPU 设备及其所属 DirectDraw 对象。 */
/* Clipper 记录窗口裁剪归属，表面持有独立引用；当前仅支持整窗口全表面填充。 */
typedef struct { uint32_t *view, refs, hwnd; } Clipper;
static Clipper clippers[16];
static uint32_t clipper_table;
static const uint8_t iid_clipper[16]={0x85,0xdb,0x14,0x6c,0x33,0xa7,0xce,0x11,0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60};
static Clipper *clip_lookup(uint32_t va) {
    for (unsigned i=0;i<16;i++) if (clippers[i].refs && va==hle_va(clippers[i].view)) return &clippers[i];
    hle_fatal("Clipper 无效对象 VA=%08X",va); return NULL;
}
static uint32_t clip_drop(Clipper *c) {
    uint32_t n=--c->refs;
    if (!n) { hle_free(c->view); *c=(Clipper){0}; }
    return n;
}
static void clip_query(void) {
    Clipper *c=clip_lookup(A32(0)); uint32_t *out=APTR(2); const uint8_t *iid=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (!iid) RET(E_POINTER,3);
    if (memcmp(iid,iid_clipper,16) && memcmp(iid,iid_unknown,16)) RET(E_NOINTERFACE,3);
    ++c->refs; *out=hle_va(c->view); RET(0,3);
}
static void clip_addref(void) { Clipper *c=clip_lookup(A32(0)); ++c->refs; RET(c->refs,1); }
static void clip_release(void) { uint32_t n=clip_drop(clip_lookup(A32(0))); RET(n,1); }
static void clip_set_hwnd(void) {
    Clipper *c=clip_lookup(A32(0)); int w,h; uint32_t hwnd=A32(2);
    if (A32(1) || (hwnd && !fy_window_extent(hwnd,&w,&h))) RET(E_INVALIDARG,3);
    c->hwnd=hwnd; RET(0,3);
}
static void clip_get_hwnd(void) {
    Clipper *c=clip_lookup(A32(0)); uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,2);
    *out=c->hwnd; RET(0,2);
}
static void clip_unsupported(void) { hle_fatal("Clipper 方法尚未实现 VA=%08X",g_cur_func); }
static void create_clipper(void) {
    lookup(A32(0)); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,4);
    *out=0;
    if (A32(1) || A32(3)) RET(E_INVALIDARG,4);
    for (unsigned i=0;i<16;i++) if (!clippers[i].refs) {
        uint32_t *v=hle_alloc(4); if (!v) RET(E_OUTOFMEMORY,4);
        *v=clipper_table; clippers[i]=(Clipper){.view=v,.refs=1}; *out=hle_va(v); RET(0,4);
    }
    RET(E_OUTOFMEMORY,4);
}
/* 前两个槽保留给 GPU 前后缓冲；其他槽存放独立的 RGB565 离屏表面或深度纹理。
 * 每个 CPU 表面都有自己的尺寸、行跨度、像素缓冲和独占访问状态。
 * 这使测色表面与文字预绘制表面可以同时存在，无需同步回读 GPU。 */
#define SURFACE_COUNT 4096 /* 场景包含大量纹理，不能沿用 UI 诊断的16槽限制。 */
#define SCRATCH_DC_BASE 0x0DC60001u
typedef struct {
    uint32_t *view, refs;
    Clipper *clip;
    /* 纹理接口与 Surface 共用存储和引用计数；第二个 DWORD 是独立虚表。 */
    uint32_t key_low,key_high;
    int key_valid;
    uint32_t width,height,pitch,depth_caps, cpu_caps;
    uint16_t *pixels;
    int locked,dc;
    /* CPU 像素只在内容或色键模式变化时重新上传，静态 UI 图像常驻 GPU。 */
    SDL_GPUTexture *sprite;
    int sprite_dirty,sprite_keyed;
    /* 深度对象没有 CPU 像素缓冲；关联的 GPU 纹理由此对象拥有。 */
    SDL_GPUTexture *depth;
    int depth_attachment; /* 0 表示未绑定；其他值为深度对象槽。 */
} SurfaceView;
static SurfaceView surfaces[SURFACE_COUNT];
static FYColorPair color_pair;
/* 派生场景绘制调用在进入包围盒测试时设置，离开该调用时立即清除。 */
int fy_scene_ignore_far_plane;


static FYSpriteRenderer sprite_renderer;
static FYSceneRenderer scene_renderer;
static DrawObject *surface_owner;
/* 仅在显式诊断设置下回读第一帧，每个进程最多一次。 */
static bool first_capture_attempted;
/* 只在明确请求时回读已完成三维场景的前缓冲，不影响普通翻转。 */
static bool scene_completed_since_flip;
static unsigned scene_flip_count,scene_draws_in_sample;
static Uint64 scene_submit_ns,scene_present_ns;
/* Guest 窗口销毁前解除真实交换链，避免 SDL 持有已失效窗口。 */
/* 二维合成、清屏、回读或替换纹理前先提交三维命令，维持原版调用顺序。 */
static void flush_sprites(void) {
    if (!fy_sprite_flush(color_pair.device,&sprite_renderer))
        hle_fatal("二维批量提交失败：%s",SDL_GetError());
}
static void flush_scene(void) {
    flush_sprites();
    Uint64 start=scene_renderer.recording?SDL_GetTicksNS():0;
    if (!fy_scene_flush(color_pair.device,&scene_renderer))
        hle_fatal("三维批量提交失败：%s",SDL_GetError());
    if (start) scene_submit_ns+=SDL_GetTicksNS()-start;
}

void fy_ddraw_release_window(void) { fy_gpu_pair_release_window(&color_pair); }
static uint32_t surface_table, texture_table;
static const uint8_t iid_texture2[16]={0x02,0x15,0x28,0x93,0xf8,0x8c,0xd0,0x11,0x89,0xab,0,0xa0,0xc9,0x05,0x41,0x29};
static const uint8_t iid_surface4[16]={0x30,0x86,0x2b,0x0b,0x35,0xad,0xd0,0x11,0x8e,0xa6,0,0x60,0x97,0x97,0xea,0x5b};
static int surface_index(uint32_t va) {
    for (int i=0;i<SURFACE_COUNT;i++) if (surfaces[i].refs && va==hle_va(surfaces[i].view)) return i;
    hle_fatal("Surface 无效对象 VA=%08X",va); return -1;
}
static void surface_query(void) {
    int i=surface_index(A32(0)); const uint8_t *iid=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (!iid) RET(E_POINTER,3);
    if (!memcmp(iid,iid_texture2,16) && (surfaces[i].cpu_caps&0x1000u)) {
        ++surfaces[i].refs; *out=hle_va(surfaces[i].view+1); RET(0,3);
    }
    if (memcmp(iid,iid_unknown,16) && memcmp(iid,iid_surface4,16)) {
        fprintf(stderr,"[Surface] 不支持 IID，caller=%08X\n",g_cur_func); RET(E_NOINTERFACE,3);
    }
    ++surfaces[i].refs; *out=hle_va(surfaces[i].view); RET(0,3);
}
static void surface_addref(void) { int i=surface_index(A32(0)); ++surfaces[i].refs; RET(surfaces[i].refs,1); }
static uint32_t surface_drop(int i) {
    uint32_t refs=--surfaces[i].refs;
    if (!refs) {
        /* 每个离屏对象释放自己的存储或深度纹理；仍处于锁定状态时明确报错。 */
        if (i>=2) {
            if (surfaces[i].locked || surfaces[i].dc) hle_fatal("释放仍被锁定的离屏表面");
            flush_scene();
            if (surfaces[i].depth) SDL_ReleaseGPUTexture(color_pair.device,surfaces[i].depth);
            if (surfaces[i].sprite) SDL_ReleaseGPUTexture(color_pair.device,surfaces[i].sprite);
            if (surfaces[i].pixels) hle_free(surfaces[i].pixels);
        }
        if (surfaces[i].clip) { clip_drop(surfaces[i].clip); surfaces[i].clip=NULL; }
        int attachment=surfaces[i].depth_attachment;
        hle_free(surfaces[i].view); surfaces[i]=(SurfaceView){0};
        if (attachment) surface_drop(attachment);
        /* 解除前表面对附属表面的所有权，调用方独立取得的引用仍有效。 */
        if (i==0 && surfaces[1].refs) surface_drop(1);
        int live=0;
        for (int j=0;j<SURFACE_COUNT;j++) live|=surfaces[j].refs!=0;
        if (!live && surface_owner) {
            fy_sprite_destroy(color_pair.device,&sprite_renderer);
            fy_scene_destroy(color_pair.device,&scene_renderer);
            fy_gpu_pair_destroy(&color_pair); draw_release(surface_owner); surface_owner=NULL;
        }
    }
    return refs;
}
static void surface_release(void) { uint32_t refs=surface_drop(surface_index(A32(0))); RET(refs,1); }
static void surface_attached(void) {
    int i=surface_index(A32(0)); const uint32_t *caps=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (!caps || caps[1] || caps[2] || caps[3]) RET(E_INVALIDARG,3);
    int target=-1;
    if (i==0 && caps[0]==4 && surfaces[1].refs) target=1;
    if (i==1 && caps[0]==0x20000 && surfaces[i].depth_attachment) target=surfaces[i].depth_attachment;
    if(target<0) RET(E_INVALIDARG,3);
    ++surfaces[target].refs; *out=hle_va(surfaces[target].view);
    fprintf(stderr,"[Surface] GetAttachedSurface %s=%08X\n",target==1?"后缓冲":"深度",*out); RET(0,3);
}
static uint32_t surface_caps(int i) { return i==0?0x2238u:i==1?0x2014u:surfaces[i].depth?surfaces[i].depth_caps:surfaces[i].cpu_caps; }
/* 仅绑定同一设备、尺寸匹配的实际深度纹理；后缓冲持有独立引用。 */
static void surface_add_attached(void) {
    int i=surface_index(A32(0)), z=surface_index(A32(1));
    if (i!=1 || z<2 || !surfaces[z].depth || surfaces[i].depth_attachment ||
        surfaces[z].width!=surface_owner->mode_w || surfaces[z].height!=surface_owner->mode_h) RET(E_INVALIDARG,2);
    surfaces[i].depth_attachment=z; ++surfaces[z].refs;
    fprintf(stderr,"[深度] 后缓冲绑定 D16 VA=%08X\n",A32(1)); RET(0,2);
}
/* 原版描述使用整数16位 Z 格式；仅公布 SDL 实际支持的 D16。 */
static void depth_format(uint32_t *f) {
    memset(f,0,32); f[0]=32; f[1]=0x400; f[3]=16; f[5]=0xffff;
}
static int depth_supported(void) {
    return color_pair.device && SDL_GPUTextureSupportsFormat(color_pair.device,SDL_GPU_TEXTUREFORMAT_D16_UNORM,
        SDL_GPU_TEXTURETYPE_2D,SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
}
static void surface_desc(void) {
    int i=surface_index(A32(0)); uint32_t *desc=APTR(1);
    if (!desc || desc[0]!=124) RET(E_INVALIDARG,2);
    /* 描述只返回原版逻辑尺寸和格式，不把 RGBA8 宿主纹理当成可锁定 RGB565 内存。 */
    fill_mode(desc,i>=2?surfaces[i].width:surface_owner->mode_w,i>=2?surfaces[i].height:surface_owner->mode_h,surface_owner->mode_bits,surface_owner->mode_masks);
    desc[1]|=1; desc[26]=surface_caps(i);
    /* 描述返回源色键，即使延迟纹理还未分配像素。 */
    if (surfaces[i].key_valid) { desc[1]|=0x10000; desc[16]=surfaces[i].key_low; desc[17]=surfaces[i].key_high; }
    if (surfaces[i].depth) { desc[1]=0x1007; desc[4]=0; depth_format(desc+18); }
    if (i==0 && surfaces[1].refs) { desc[1]|=0x20; desc[5]=1; }
    RET(0,2);
}
static void surface_get_caps(void) {
    int i=surface_index(A32(0)); uint32_t *caps=APTR(1);
    if (!caps) RET(E_POINTER,2);
    memset(caps,0,16); caps[0]=surface_caps(i); RET(0,2);
}
/* 表面替换裁剪器前先取得新引用，支持重复设置及解除绑定。 */
static void capture_scene_once(void);
static void surface_set_clipper(void) {
    int i=surface_index(A32(0)); Clipper *next=A32(1)?clip_lookup(A32(1)):NULL;
    if (i>=2 && next) RET(E_NOTIMPL,2);
    if (next) ++next->refs;
    if (surfaces[i].clip) clip_drop(surfaces[i].clip);
    surfaces[i].clip=next; RET(0,2);
}
/* 把原版二维坐标投影到内部目标中央的 4:3 区域。端点统一取整，避免相邻图块留缝。 */
static bool draw_ui_sprite(int dst,SDL_GPUTexture *texture,int sw,int sh,SDL_Rect from,SDL_Rect to) {
    int w=surface_owner->mode_w,h=surface_owner->mode_h;
    SDL_Rect area=fy_view_rect(color_pair.width,color_pair.height,w,h);
    int left=area.x+(int)((int64_t)to.x*area.w/w),top=area.y+(int)((int64_t)to.y*area.h/h);
    to=(SDL_Rect){left,top,area.x+(int)((int64_t)(to.x+to.w)*area.w/w)-left,
        area.y+(int)((int64_t)(to.y+to.h)*area.h/h)-top};
    if (scene_renderer.recording) flush_scene();
    sprite_renderer.recording=color_pair.window && !scene_renderer.recording;
    return fy_sprite_draw(color_pair.device,&sprite_renderer,color_pair.targets[dst],
        color_pair.width,color_pair.height,texture,sw,sh,from,to);
}

/* Blt 和 BltFast 共用源纹理。只在内容或色键状态有变化时重新上传。 */
static int prepare_sprite(SurfaceView *s,bool keyed) {
    if (!s->sprite) {
        s->sprite=fy_gpu_texture_create(color_pair.device,s->width,s->height);
        if (!s->sprite) hle_fatal("Blt 创建采样纹理失败：%s",SDL_GetError());
        s->sprite_dirty=1;
    }
    int uploaded=0;
    if (s->sprite_dirty || s->sprite_keyed!=keyed) {
        flush_scene();
        if (!fy_gpu_texture_upload_keyed(&color_pair,s->sprite,s->width,s->height,SDL_PIXELFORMAT_RGB565,
            s->pixels,s->pitch,keyed,s->key_low,s->key_high)) hle_fatal("Blt 上传失败：%s",SDL_GetError());
        s->sprite_dirty=0; s->sprite_keyed=keyed; uploaded=1;
    }
    return uploaded;
}

static bool blt_rect(const int32_t *r,int width,int height,SDL_Rect *out) {
    int l=r?r[0]:0,t=r?r[1]:0,rr=r?r[2]:width,b=r?r[3]:height;
    if (l<0 || t<0 || rr<=l || b<=t || rr>width || b>height) return false;
    *out=(SDL_Rect){l,t,rr-l,b-t};
    return true;
}

/* 无源表面的颜色填充：CPU 离屏表面支持明确的矩形范围；GPU 目前仅支持整面。
 * RGB565 通道按实际位宽归一化，直接由 GPU 清屏，不需要 CPU 像素缓冲。 */
static void surface_blt(void) {
    int i=surface_index(A32(0)); const uint32_t *fx=APTR(5);
    uint32_t flags=A32(4);
    if (surfaces[i].clip) {
        int w,h;
        if (surfaces[i].clip->hwnd!=surface_owner->hwnd || !fy_window_extent(surface_owner->hwnd,&w,&h) || w!=(int)surface_owner->mode_w || h!=(int)surface_owner->mode_h)
            hle_fatal("Blt 尚不支持该裁剪范围");
    }
    /* 菜单的矩形复制可缩放，色键比较使用源 RGB565 像素，目标仍用高清缓冲。 */
    if (A32(2) && (flags==0x01008000 || flags==0x01000000)) {
        int src=surface_index(A32(2));
        SurfaceView *input=&surfaces[src];
        bool keyed=(flags&0x8000)!=0;
        if (i>=2 || src<2 || !input->pixels || input->locked || input->dc || surfaces[i].locked ||
            (keyed && !input->key_valid) || (fx && fx[0]!=100))
            hle_fatal("Surface.Blt 尚未支持的复制 caller=%08X dst=%d src=%d flags=%08X",g_cur_func,i,src,flags);
        SDL_Rect from,to;
        if (!blt_rect(APTR(3),input->width,input->height,&from) ||
            !blt_rect(APTR(1),surface_owner->mode_w,surface_owner->mode_h,&to)) RET(DDERR_INVALIDRECT,6);
        prepare_sprite(input,keyed);
        if (!draw_ui_sprite(i,input->sprite,input->width,input->height,from,to))
            hle_fatal("Surface.Blt GPU 合成失败：%s",SDL_GetError());
        /* 首次成功的带色键调用保留调用点，方便把物理机复测与旧崩溃日志对应起来。 */
        static bool reported_keyed_blt;
        if (keyed && !reported_keyed_blt) {
            reported_keyed_blt=true;
            fprintf(stderr,"[Blt 源色键] caller=%08X dst=%d src=%d %dx%d -> %dx%d\n",
                g_cur_func,i,src,from.w,from.h,to.w,to.h);
        }
        RET(0,6);
    }
    if (A32(2) || A32(3) || (flags!=0x400 && flags!=0x1000400) || !fx || fx[0]!=100 ||
        surface_owner->mode_bits!=16 || memcmp(surface_owner->mode_masks,rgb565,sizeof(rgb565)))
        hle_fatal("Surface.Blt 未支持参数 caller=%08X flags=%08X",g_cur_func,flags);
    uint32_t value=fx[20];
    uint32_t w=i>=2?surfaces[i].width:surface_owner->mode_w,h=i>=2?surfaces[i].height:surface_owner->mode_h;
    int32_t left=0,top=0,right=(int32_t)w,bottom=(int32_t)h;
    if (A32(1)) {
        const int32_t *r=APTR(1); left=r[0]; top=r[1]; right=r[2]; bottom=r[3];
        if (left<0 || top<0 || right<left || bottom<top || (uint32_t)right>w || (uint32_t)bottom>h)
            hle_fatal("Blt 填充矩形越界 index=%d rect=%d,%d,%d,%d size=%ux%u",i,left,top,right,bottom,w,h);
    }
    SDL_FColor color={(float)((value>>11)&31)/31.0f,(float)((value>>5)&63)/63.0f,(float)(value&31)/31.0f,1};
    if (i>=2) {
        SurfaceView *s=&surfaces[i];
        if (!s->pixels || s->locked || s->dc) hle_fatal("离屏表面不可进行 CPU 填充");
        /* 仅填充可见像素，保留行末对齐字节。 */
        for (int32_t y=top;y<bottom;y++) {
            uint16_t *row=(uint16_t *)((uint8_t *)s->pixels+(size_t)y*s->pitch);
            for (int32_t x=left;x<right;x++) row[x]=(uint16_t)value;
        }
        s->sprite_dirty=1;
        if (A32(1)) DRAW_TRACE("[Surface] CPU 矩形填充 index=%d rect=%d,%d,%d,%d\n",i,left,top,right,bottom);
        RET(0,6);
    }
    if (left || top || right!=(int32_t)w || bottom!=(int32_t)h)
        hle_fatal("GPU 部分矩形填充尚未实现 index=%d rect=%d,%d,%d,%d",i,left,top,right,bottom);
    flush_scene();
    if (!fy_gpu_pair_clear(&color_pair,(unsigned)i,color)) hle_fatal("GPU 颜色填充失败：%s",SDL_GetError());
    DRAW_TRACE("[Surface] GPU 整面填充 index=%d RGB565=%04X\n",i,value&0xffff);
    RET(0,6);
}
/* CPU 离屏表面支持完整表面的独占 Lock 及匹配 Unlock；主/后表面禁止走 CPU 路径。 */
static void surface_lock(void) {
    int i=surface_index(A32(0)); uint32_t *desc=APTR(2);
    if (i<2 && !A32(1) && !(A32(3)&~0x831u) && !A32(4) &&
        desc && desc[0]==124 && !surfaces[i].locked) {
        /* 0041B2FC 截图后直接按行复制，必须提供有效的原版地址和行距。 */
        int w=surface_owner->mode_w,h=surface_owner->mode_h;
        void *pixels=hle_alloc(w*h*4);
        SDL_Surface *dst=pixels?SDL_CreateSurfaceFrom(w,h,SDL_PIXELFORMAT_RGB565,pixels,w*2):NULL;
        flush_scene();
        if (!dst || !fy_gpu_pair_read_surface(&color_pair,i,dst))
            hle_fatal("菜单背景回读失败：%s",SDL_GetError());
        SDL_DestroySurface(dst);
        memcpy((uint16_t*)pixels+w*h,pixels,w*h*2);
        surfaces[i].pixels=pixels;
        surfaces[i].locked=1;
        fill_mode(desc,w,h,16,rgb565);
        desc[1]|=0x801; desc[9]=hle_va(pixels); desc[26]=surface_caps(i);
        DRAW_TRACE("[菜单截图] 表面=%d 逻辑大小=%dx%d\n",i,w,h);
        RET(0,5);
    }
    if (i<2 || !surfaces[i].pixels) RET(E_NOTIMPL,5);
    SurfaceView *s=&surfaces[i];
    /* WAIT、READONLY、WRITEONLY 和 NOSYSLOCK 在同步 CPU 暂存上不需要额外操作。
     * 不支持矩形局部锁定和事件参数，避免返回错误的像素地址。 */
    if (A32(1) || (A32(3)&~0x831u) || A32(4) || !desc || desc[0]!=124 || s->locked || s->dc) {
        fprintf(stderr,"[Lock] 拒绝 rect=%08X flags=%08X event=%08X\n",A32(1),A32(3),A32(4));
        RET(E_INVALIDARG,5);
    }
    fill_mode(desc,s->width,s->height,16,rgb565); desc[1]|=0x801; desc[9]=hle_va(s->pixels); desc[26]=s->cpu_caps;
    if (s->key_valid) { desc[1]|=0x10000; desc[16]=s->key_low; desc[17]=s->key_high; }
    s->locked=1; RET(0,5);
}
static void surface_unlock(void) {
    int i=surface_index(A32(0));
    if (A32(1) || !surfaces[i].locked) RET(E_INVALIDARG,2);
    if (i<2) {
        /* 读档列表会混合选中行。比较锁定前的副本，只回写有变化的区域，
         * 截图只读时保持原始高清目标，不做 RGB565 往返转换。 */
        int w=surface_owner->mode_w,h=surface_owner->mode_h;
        uint16_t *data=surfaces[i].pixels,*original=data+w*h;
        int left=w,right=0,top=h,bottom=0;
        for (int y=0;y<h;y++) {
            if (!memcmp(data+y*w,original+y*w,w*2)) continue;
            if (top>y) top=y;
            bottom=y+1;
            for (int x=0;x<w;x++) if (data[y*w+x]!=original[y*w+x]) {
                if (x<left) left=x;
                if (x>=right) right=x+1;
            }
        }
        if (left<right) {
            SDL_Rect src={0,0,right-left,bottom-top},dst={left,top,src.w,src.h};
            SDL_GPUTexture *tile=fy_gpu_texture_create(color_pair.device,src.w,src.h);
            if (!tile || !fy_gpu_texture_upload(&color_pair,tile,src.w,src.h,SDL_PIXELFORMAT_RGB565,data+top*w+left,w*2) ||
                !draw_ui_sprite(i,tile,src.w,src.h,src,dst))
                hle_fatal("菜单像素回写失败：%s",SDL_GetError());
            flush_sprites();
            SDL_ReleaseGPUTexture(color_pair.device,tile);
        }
        hle_free(surfaces[i].pixels);
        surfaces[i].pixels=NULL; surfaces[i].locked=0;
        RET(0,2);
    }
    /* 文字预绘制完成后，仅统计真实 Guest 写入的像素，验证栅格化已进入游戏缓冲。 */
    if (fy_draw_trace && (surfaces[i].width==400 && surfaces[i].height==20)) {
        unsigned ink=0;
        for (unsigned y=0;y<20;y++) {
            const uint16_t *row=(const uint16_t *)((const uint8_t *)surfaces[i].pixels+y*surfaces[i].pitch);
            for (unsigned x=0;x<400;x++) ink+=row[x]!=0;
        }
        fprintf(stderr,"[文字离屏] 非零像素=%u/8000\n",ink);
    }
    /* 仅对纹理资源记录解锁时的像素统计；这属于无界面诊断，不进入正式高频绘制路径。 */
    if (fy_draw_trace && (surfaces[i].cpu_caps&0x1000u)) {
        SurfaceView *s=&surfaces[i]; unsigned nonzero=0;
        for (unsigned y=0;y<s->height;y++) {
            const uint16_t *row=(const uint16_t *)((const uint8_t *)s->pixels+y*s->pitch);
            for (unsigned x=0;x<s->width;x++) nonzero+=row[x]!=0;
        }
        fprintf(stderr,"[Texture2 CPU] %ux%u 非零像素=%u/%u VA=%08X\n",s->width,s->height,nonzero,s->width*s->height,A32(0));
    }
    surfaces[i].locked=0; surfaces[i].sprite_dirty=1; RET(0,2);
}
static void surface_get_dc(void) {
    int i=surface_index(A32(0)); uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,2);
    *out=0;
    if (i<2 || !surfaces[i].pixels) RET(E_NOTIMPL,2);
    if (surfaces[i].locked || surfaces[i].dc) RET(E_INVALIDARG,2);
    surfaces[i].dc=1; *out=SCRATCH_DC_BASE+(uint32_t)(i-2); RET(0,2);
}
static void surface_release_dc(void) {
    int i=surface_index(A32(0));
    if (i<2 || !surfaces[i].dc || A32(1)!=SCRATCH_DC_BASE+(uint32_t)(i-2)) RET(E_INVALIDARG,2);
    surfaces[i].dc=0; surfaces[i].sprite_dirty=1; RET(0,2);
}
/* COLORREF 是 0x00BBGGRR；显式量化到 RGB565，再按位宽恢复 GDI 返回色。
 * 这里仅处理 CPU 离屏表面，不将 GDI 绘制推广到主渲染目标。 */
static uint32_t unpack565(uint16_t pixel) {
    uint32_t r=(pixel>>11)&31,g=(pixel>>5)&63,b=pixel&31;
    return ((r<<3)|(r>>2)) | (((g<<2)|(g>>4))<<8) | (((b<<3)|(b>>2))<<16);
}
/* DC 句柄只映射到当前处于 GetDC 状态的离屏对象；不能跨对象写像素。 */
static SurfaceView *scratch_from_dc(uint32_t dc) {
    if (dc>=SCRATCH_DC_BASE && dc-SCRATCH_DC_BASE<SURFACE_COUNT-2) {
        SurfaceView *s=&surfaces[2+dc-SCRATCH_DC_BASE];
        if (s->refs && s->dc) return s;
    }
    hle_fatal("像素操作尚未支持此 DC=%08X",dc); return NULL;
}
/* 为 SDL 提供当前有效的 CPU DC 像素视图。SDL 不拥有 Guest 内存，
 * 销毁此临时视图不会释放表面资源，也不会触发 GPU 回读。 */
SDL_Surface *fy_scratch_dc_surface(uint32_t dc) {
    if (dc>=SCRATCH_DC_BASE && dc-SCRATCH_DC_BASE<SURFACE_COUNT-2) {
        SurfaceView *s=&surfaces[2+dc-SCRATCH_DC_BASE];
        if (s->refs && s->dc && s->pixels)
            return SDL_CreateSurfaceFrom((int)s->width,(int)s->height,SDL_PIXELFORMAT_RGB565,s->pixels,(int)s->pitch);
    }
    return NULL;
}
static void scratch_get_pixel(void) {
    SurfaceView *s=scratch_from_dc(A32(0));
    if (A32(1)>=s->width || A32(2)>=s->height) RET(UINT32_MAX,3);
    const uint16_t *row=(const uint16_t *)((const uint8_t *)s->pixels+A32(2)*s->pitch);
    RET(unpack565(row[A32(1)]),3);
}
static void scratch_set_pixel(void) {
    SurfaceView *s=scratch_from_dc(A32(0));
    if (A32(1)>=s->width || A32(2)>=s->height) RET(UINT32_MAX,4);
    uint32_t c=A32(3);
    uint16_t px=(uint16_t)(((c&0xf8)<<8)|((c&0xfc00)>>5)|((c&0xf80000)>>19));
    uint16_t *row=(uint16_t *)((uint8_t *)s->pixels+A32(2)*s->pitch);
    row[A32(1)]=px; RET(unpack565(px),4);
}
static void surface_set_color_key(void) {
    int i=surface_index(A32(0)); const uint32_t *key=APTR(2);
    /* 源色键属于资源描述，与像素是否已经分配无关。NULL 清除色键。
     * 单色键与颜色范围均用原版 RGB565 数值表示。 */
    if (i<2 || surfaces[i].depth || (A32(1)!=8 && A32(1)!=9)) RET(E_INVALIDARG,3);
    if (key && (key[0]>key[1] || key[1]>0xffffu)) RET(E_INVALIDARG,3);
    surfaces[i].key_low=key?key[0]:0; surfaces[i].key_high=key?key[1]:0;
    surfaces[i].key_valid=key!=NULL; surfaces[i].sprite_dirty=1;
    DRAW_TRACE("[Surface] 源色键=%04X-%04X 有效=%u\n",surfaces[i].key_low,surfaces[i].key_high,surfaces[i].key_valid); RET(0,3);
}
/* 当前实际 BltFast 为 CPU 离屏表面到 GPU 颜色目标的1:1带源色键合成。
 * 只在内容或色键变化时上传纹理；绘制复用 SDL 上游着色器、顶点缓冲和管线。 */
static void surface_blt_fast(void) {
    int dst=surface_index(A32(0)), src=surface_index(A32(3));
    SurfaceView *s=&surfaces[src]; const int32_t *r=APTR(4); uint32_t flags=A32(5);
    bool keyed=(flags&1)!=0;
    if (dst>=2 || src<2 || !s->pixels || s->dc || s->locked || (flags&~0x11u) || (keyed && !s->key_valid))
        hle_fatal("BltFast 尚未支持 dst=%d src=%d flags=%08X",dst,src,flags);
    int32_t l=r?r[0]:0,t=r?r[1]:0,rr=r?r[2]:(int32_t)s->width,b=r?r[3]:(int32_t)s->height;
    uint32_t x=A32(1),y=A32(2);
    /* 空矩形、反向矩形和越界矩形属于 API 参数错误，不是未实现的 GPU 操作。
     * 返回 DirectDraw 错误码供原版决定如何处理，不提交命令、不修改目标像素。
     * 先比较有符号边界，再计算宽高，避免非法差值造成溢出。 */
    if (l<0 || t<0 || rr<=l || b<=t || (uint32_t)rr>s->width || (uint32_t)b>s->height ||
        (uint64_t)x+(rr-l)>surface_owner->mode_w || (uint64_t)y+(b-t)>surface_owner->mode_h) {
        /* 原版光标每帧还会请求一张空的 64×64 表面。保留错误码，普通启动只记首次及累计次数。 */
        static unsigned empty_count;
        if (!fy_draw_trace && g_cur_func==0x0041be00 && dst==1 && src==2 &&
            s->width==64 && s->height==64 && (l==0 || l==1) && t==l && !rr && !b && ++empty_count>1) {
            if (!(empty_count%3600)) fprintf(stderr,"[BltFast] 同一空矩形累计=%u\n",empty_count);
            RET(DDERR_INVALIDRECT,6);
        }
        fprintf(stderr,"[BltFast 参数错误] DDERR_INVALIDRECT dst=%d src=%d dstxy=%u,%u srcRect=%d,%d,%d,%d srcsize=%ux%u target=%ux%u caller=%08X\n",dst,src,x,y,l,t,rr,b,s->width,s->height,surface_owner->mode_w,surface_owner->mode_h,g_cur_func);
        RET(DDERR_INVALIDRECT,6);
    }
    int uploaded=prepare_sprite(s,keyed);
    SDL_Rect from={l,t,rr-l,b-t},to={(int)x,(int)y,rr-l,b-t};
    /* 二维正交投影使用原版坐标，GPU 会将整个视口铺满实际颜色目标。 */
    if (!draw_ui_sprite(dst,s->sprite,s->width,s->height,from,to)) hle_fatal("BltFast GPU 合成失败：%s",SDL_GetError());
    DRAW_TRACE("[BltFast GPU] dst=%d src=%d %dx%d at=%u,%u flags=%08X key=%04X-%04X upload=%d\n",
        dst,src,from.w,from.h,x,y,flags,s->key_low,s->key_high,uploaded);
    RET(0,6);
}
/* 横向裁剪和三维投影采用同一倍率，原版的 4:3 包围盒检查也能覆盖宽屏两侧。 */
static float scene_horizontal_scale(void) {
    return (float)color_pair.height*surface_owner->mode_w/(color_pair.width*surface_owner->mode_h);
}
int fy_scene_prepare_bounds(uint32_t transform) {
    if (!color_pair.window || !surface_owner) return 0;
    float matrix[16];
    memcpy(matrix,hle_ptr(transform),sizeof(matrix));
    float scale=scene_horizontal_scale();
    for (unsigned i=0;i<16;i+=4) matrix[i]*=scale;
    memcpy(hle_ptr(transform),matrix,sizeof(matrix));
    return 1;
}

/* 在场景外换色彩和深度目标。全部分配并初始化后才替换现有资源。 */
bool fy_resize_desktop_targets(int w,int h) {
    if (w==color_pair.width && h==color_pair.height) return true;
    SDL_GPUDevice *device=color_pair.device;
    SDL_GPUTexture *targets[2]={0}, *depth[SURFACE_COUNT]={0};
    SDL_GPUTextureCreateInfo info={.type=SDL_GPU_TEXTURETYPE_2D,
        .format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage=SDL_GPU_TEXTUREUSAGE_COLOR_TARGET|SDL_GPU_TEXTUREUSAGE_SAMPLER,
        .width=w,.height=h,.layer_count_or_depth=1,.num_levels=1,.sample_count=SDL_GPU_SAMPLECOUNT_1};
    for (int i=0;i<2;i++) {
        targets[i]=SDL_CreateGPUTexture(device,&info);
        if (!targets[i]) goto fail;
    }
    info.format=SDL_GPU_TEXTUREFORMAT_D16_UNORM;
    info.usage=SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    for (int i=2;i<SURFACE_COUNT;i++) if (surfaces[i].depth) {
        depth[i]=SDL_CreateGPUTexture(device,&info);
        if (!depth[i]) goto fail;
    }

    /* 保留两张缓冲的 4:3 界面内容，避免停在静态菜单时切换后丢失画面。 */
    flush_scene();
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(device);
    if (!cmd) goto fail;
    SDL_Rect from=fy_view_rect(color_pair.width,color_pair.height,4,3);
    SDL_Rect to=fy_view_rect(w,h,4,3);
    for (int i=0;i<2;i++) {
        SDL_GPUBlitInfo blit={
            .source={.texture=color_pair.targets[i],.x=from.x,.y=from.y,.w=from.w,.h=from.h},
            .destination={.texture=targets[i],.x=to.x,.y=to.y,.w=to.w,.h=to.h},
            .load_op=SDL_GPU_LOADOP_CLEAR,.clear_color={0,0,0,1},.filter=SDL_GPU_FILTER_NEAREST};
        SDL_BlitGPUTexture(cmd,&blit);
    }
    for (int i=2;i<SURFACE_COUNT;i++) if (depth[i]) {
        SDL_GPUDepthStencilTargetInfo ds={.texture=depth[i],.clear_depth=1,.load_op=SDL_GPU_LOADOP_CLEAR,
            .store_op=SDL_GPU_STOREOP_STORE,.stencil_load_op=SDL_GPU_LOADOP_DONT_CARE,
            .stencil_store_op=SDL_GPU_STOREOP_DONT_CARE};
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd,NULL,0,&ds));
    }
    if (!SDL_SubmitGPUCommandBuffer(cmd)) goto fail;

    /* 原版表面句柄保持有效，只更新这些句柄背后的宿主纹理。 */
    for (int i=0;i<2;i++) {
        SDL_ReleaseGPUTexture(device,color_pair.targets[i]);
        color_pair.targets[i]=targets[i];
    }
    for (int i=2;i<SURFACE_COUNT;i++) if (depth[i]) {
        SDL_ReleaseGPUTexture(device,surfaces[i].depth);
        surfaces[i].depth=depth[i];
    }
    color_pair.width=w;
    color_pair.height=h;
    return true;

fail:
    for (int i=0;i<2;i++) if (targets[i]) SDL_ReleaseGPUTexture(device,targets[i]);
    for (int i=2;i<SURFACE_COUNT;i++) if (depth[i]) SDL_ReleaseGPUTexture(device,depth[i]);
    return false;
}

/* 翻转链交换两个实际 GPU 纹理的角色，而不是复制整帧像素。
 * Guest 的前后表面身份保持不变，后表面的深度关联也保持不变。
 * 桌面模式独立提交交换链；无界面模式仍只验证离屏翻转。 */
extern void fy_menu_test_step(void);
static void surface_flip(void) {
    flush_scene();
    int i=surface_index(A32(0));
    uint32_t override=A32(1),flags=A32(2);
    /* 只接受双缓冲链、默认或明确指定后缓冲，以及 WAIT/NOVSYNC 标志。
     * 桌面模式由选定的交换链模式控制呈现节奏，离屏模式不等待显示刷新。 */
    if (i!=0 || !surfaces[1].refs || !color_pair.device ||
        (override && override!=hle_va(surfaces[1].view)) || (flags&~9u)) {
        hle_fatal("Flip 未支持请求 index=%d override=%08X flags=%08X",i,override,flags);
    }
    SDL_GPUTexture *old_front=color_pair.targets[0];
    color_pair.targets[0]=color_pair.targets[1];
    color_pair.targets[1]=old_front;
    if (color_pair.window) {
        color_pair.ui_only=!scene_completed_since_flip;
        Uint64 before=color_pair.presented;
        Uint64 present_begin=SDL_GetTicksNS();
        if (!fy_gpu_pair_present(&color_pair)) hle_fatal("GPU 窗口呈现失败：%s",SDL_GetError());
        if (scene_completed_since_flip) scene_present_ns+=SDL_GetTicksNS()-present_begin;
        extern void fy_battle_frame_presented(int scene);
        if (color_pair.presented!=before) fy_battle_frame_presented(scene_completed_since_flip);
        /* 仅首帧和每120次提交输出统计，避免正式帧循环频繁打印。 */
        if (color_pair.presented!=before && (color_pair.presented==1 || color_pair.presented%120==0))
            fprintf(stderr,"[Flip 交换链] 已提交=%llu 跳过=%llu\n",
                (unsigned long long)color_pair.presented,(unsigned long long)color_pair.skipped);
    } else {
        fprintf(stderr,"[Flip 离屏] GPU 前后颜色目标已交换 flags=%08X（未呈现到窗口）\n",flags);
    }
    const char *capture=getenv("FY_CAPTURE_FIRST_FRAME");
    if (!first_capture_attempted && capture && !strcmp(capture,"1")) {
        first_capture_attempted=true;
        bool saved=fy_gpu_pair_capture_ppm(&color_pair,0,"fy-first-frame.ppm");
        fprintf(stderr,"[首帧诊断] GPU 前表面回读 %s（仅本地文件，非窗口呈现）\n",saved?"通过":"失败");
    }
    if(scene_completed_since_flip) {
        scene_completed_since_flip=false;
        ++scene_flip_count;
        /* 仅统计三维场景之间的实际墙钟时间，包含垂直同步等待，不能代表逻辑帧率。 */
        static Uint64 start;
        Uint64 now=SDL_GetTicks();
#ifdef _WIN32
        if ((scene_flip_count-1)%120==0) {
            extern void fy_report_cpu(unsigned long long now);
            extern unsigned fy_audio_callback_count(void),fy_audio_error_count(void);
            fy_report_cpu(now);
            fprintf(stderr,"[音频] 累计提交=%u 失败=%u\n",fy_audio_callback_count(),fy_audio_error_count());
        }
#endif
        if (scene_flip_count==1) {
            start=now;
            extern void fy_report_logic_steps(void);
            fy_report_logic_steps();
            scene_draws_in_sample=0; scene_submit_ns=scene_present_ns=0; scene_renderer.submissions=0;
        }
        else if ((scene_flip_count-1)%120==0) {
            fprintf(stderr,"[三维统计] 帧=%u 最近120帧耗时=%llu毫秒 已创建管线=%u 提交=%u 提交耗时=%.1fms 呈现耗时=%.1fms\n",
                scene_flip_count,(unsigned long long)(now-start),scene_renderer.created,
                scene_draws_in_sample,scene_submit_ns/1000000.0,scene_present_ns/1000000.0);
            fprintf(stderr,"[三维批次] GPU提交=%u\n",scene_renderer.submissions);
            extern void fy_report_logic_steps(void);
            fy_report_logic_steps();
            scene_draws_in_sample=0; scene_submit_ns=scene_present_ns=0; scene_renderer.submissions=0;
            start=now;
        }
        const char *number=getenv("FY_CAPTURE_SCENE_FLIP");
        const char *path=getenv("FY_CAPTURE_SCENE_FRONT");
        if(number && *number && path && *path) {
            char *end=NULL;
            unsigned long requested=strtoul(number,&end,10);
            /* 仅接受完整的正整数，默认不回读。 */
            if(end && !*end && requested>0 && requested==scene_flip_count) {
                bool saved=fy_gpu_pair_capture_ppm(&color_pair,0,path);
                fprintf(stderr,"[三维前表面诊断] frame=%u capture=%s\n",scene_flip_count,saved?"通过":"失败");
            }
        }
    }
    fy_menu_test_step();
    RET(0,3);
}
/* Texture2 是独立的 COM 接口视图，IUnknown 必须返回同一个 Surface 身份。
 * 用共享引用计数保证调用方释放其中一个视图后另一个仍然有效。 */
static int texture_index(uint32_t va) {
    for (int i=2;i<SURFACE_COUNT;i++)
        if (surfaces[i].refs && (surfaces[i].cpu_caps&0x1000u) &&
            va==hle_va(surfaces[i].view+1)) return i;
    return -1;
}
static void texture_query(void) {
    int i=texture_index(A32(0)); uint32_t *out=APTR(2); const uint8_t *iid=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (i<0 || !iid) RET(E_INVALIDARG,3);
    if (!memcmp(iid,iid_texture2,16)) *out=hle_va(surfaces[i].view+1);
    else if (!memcmp(iid,iid_unknown,16) || !memcmp(iid,iid_surface4,16)) *out=hle_va(surfaces[i].view);
    else RET(E_NOINTERFACE,3);
    ++surfaces[i].refs; RET(0,3);
}
static void texture_addref(void) {
    int i=texture_index(A32(0)); if(i<0) hle_fatal("无效 Texture2 对象");
    ++surfaces[i].refs; RET(surfaces[i].refs,1);
}
static void texture_release(void) {
    int i=texture_index(A32(0)); if(i<0) hle_fatal("无效 Texture2 对象");
    uint32_t refs=surface_drop(i); RET(refs,1);
}
/* Load 将同尺寸 RGB565 源纹理复制到目标，并提交实际 GPU 上传。
 * 先验证两端状态，再创建新的纹理；失败时不替换原有资源。 */
static void texture_load(void) {
    int i=texture_index(A32(0)), j=texture_index(A32(1));
    if (i<0 || j<0) RET(E_INVALIDARG,2);
    SurfaceView *dst=&surfaces[i], *src=&surfaces[j];
    if (dst->width!=src->width || dst->height!=src->height ||
        dst->pitch!=src->pitch || dst->locked || src->locked || dst->dc || src->dc) RET(E_INVALIDARG,2);
    /* 源存在色键时复制；源没有色键时保留目标已有色键。
     * 先保存候选状态，只有 GPU 上传成功才修改目标。 */
    bool keyed=src->key_valid || dst->key_valid;
    uint32_t low=src->key_valid?src->key_low:dst->key_low;
    uint32_t high=src->key_valid?src->key_high:dst->key_high;
    if (!src->pixels) RET(E_INVALIDARG,2);
    /* 延迟分配目标首次 Load 时才创建 CPU 兼容副本，上传失败则回滚。 */
    uint16_t *new_pixels=NULL;
    if (!dst->pixels) {
        new_pixels=hle_alloc((size_t)dst->pitch*dst->height);
        if (!new_pixels) RET(E_OUTOFMEMORY,2);
    }
    SDL_GPUTexture *gpu=fy_gpu_texture_create(color_pair.device,src->width,src->height);
    if (!gpu) { if (new_pixels) hle_free(new_pixels); RET(E_OUTOFMEMORY,2); }
    if (!fy_gpu_texture_upload_keyed(&color_pair,gpu,src->width,src->height,
        SDL_PIXELFORMAT_RGB565,src->pixels,src->pitch,keyed,low,high)) {
        SDL_ReleaseGPUTexture(color_pair.device,gpu); if (new_pixels) hle_free(new_pixels); RET(E_NOTIMPL,2);
    }
    if (new_pixels) dst->pixels=new_pixels;
    if (i!=j) memcpy(dst->pixels,src->pixels,(size_t)src->pitch*src->height);
    if (dst->sprite) {
        flush_scene();
        SDL_ReleaseGPUTexture(color_pair.device,dst->sprite);
    }
    dst->sprite=gpu; dst->sprite_dirty=0; dst->sprite_keyed=keyed;
    dst->key_valid=keyed; dst->key_low=low; dst->key_high=high;
    DRAW_TRACE("[Texture2] 实际 RGB565 上传 %ux%u src=%d dst=%d\n",src->width,src->height,j,i);
    RET(0,2);
}
static void texture_unsupported(void) {
    hle_fatal("Texture2 方法尚未实现 caller=%08X",g_cur_func);
}
static void surface_unsupported(void) {
    surface_index(A32(0)); hle_fatal("Surface 方法尚未实现，调用方 VA=%08X",g_cur_func);
}
/* 只有真实 SDL_GPU 颜色目标创建成功，才能交付 Guest 表面；
 * 翻转只接管离屏前后缓冲角色，一般 Blt 与桌面呈现仍未完成。 */
static void create_surface(void) {
    DrawObject *o=lookup(A32(0)); const uint32_t *desc=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,4);
    *out=0;
    if (!desc || A32(0)!=hle_va(o->views+1) || desc[0]!=124 || A32(3) || !o->hwnd) RET(E_INVALIDARG,4);
    DRAW_TRACE("[图形资源请求] DDSURFACEDESC2 size=%u flags=%08X caps=%08X width=%u height=%u backbuffers=%u logical=%ux%u/%u\n",desc[0],desc[1],desc[26],desc[3],desc[2],desc[5],o->mode_w,o->mode_h,o->mode_bits);
    /* DDSD_PIXELFORMAT 表明原版明确指定像素布局；保留实际掩码供后续纹理接管。 */
    if ((desc[1]&0x1000u) && (desc[26]&0x1000u))
        DRAW_TRACE("[纹理格式请求] size=%u flags=%08X fourcc=%08X bits=%u masks=%08X/%08X/%08X/%08X\n",
                desc[18],desc[19],desc[20],desc[21],desc[22],desc[23],desc[24],desc[25]);
    if (!fy_gpu_boot_enabled) hle_fatal("CreateSurface 需要实际 SDL_GPU 资源，诊断模式不创建虚假表面");
    /* 游戏请求 D16 深度表面时，实际创建独立深度纹理，并提交一次深度初始化。
     * 不分配 Guest 像素，也不把它混入 CPU 测色或文字路径。 */
    if (desc[26]&0x20000) {
        uint32_t f[8]; depth_format(f);
        if (surface_owner!=o || desc[1]!=0x1007 || (desc[26]!=0x24000 && desc[26]!=0x20800) ||
            desc[3]!=o->mode_w || desc[2]!=o->mode_h || memcmp(desc+18,f,32) || !depth_supported()) RET(E_INVALIDARG,4);
        for (int i=2;i<SURFACE_COUNT;i++) if (!surfaces[i].refs) {
            SDL_GPUTextureCreateInfo info={.type=SDL_GPU_TEXTURETYPE_2D,.format=SDL_GPU_TEXTUREFORMAT_D16_UNORM,
                .usage=SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,.width=color_pair.width,.height=color_pair.height,
                .layer_count_or_depth=1,.num_levels=1,.sample_count=SDL_GPU_SAMPLECOUNT_1};
            SDL_GPUTexture *z=SDL_CreateGPUTexture(color_pair.device,&info);
            if (!z) RET(E_OUTOFMEMORY,4);
            uint32_t *v=hle_alloc(4);
            if (!v) { SDL_ReleaseGPUTexture(color_pair.device,z); RET(E_OUTOFMEMORY,4); }
            SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(color_pair.device);
            SDL_GPUDepthStencilTargetInfo ds={.texture=z,.clear_depth=1,.load_op=SDL_GPU_LOADOP_CLEAR,
                .store_op=SDL_GPU_STOREOP_STORE,.stencil_load_op=SDL_GPU_LOADOP_DONT_CARE,.stencil_store_op=SDL_GPU_STOREOP_DONT_CARE};
            SDL_GPURenderPass *pass=cmd?SDL_BeginGPURenderPass(cmd,NULL,0,&ds):NULL;
            if (!pass) { if(cmd) SDL_CancelGPUCommandBuffer(cmd); hle_free(v); SDL_ReleaseGPUTexture(color_pair.device,z); RET(E_NOTIMPL,4); }
            SDL_EndGPURenderPass(pass);
            if (!SDL_SubmitGPUCommandBuffer(cmd)) { hle_free(v); SDL_ReleaseGPUTexture(color_pair.device,z); RET(E_NOTIMPL,4); }
            *v=surface_table; surfaces[i]=(SurfaceView){.view=v,.refs=1,.width=desc[3],.height=desc[2],.depth_caps=desc[26],.depth=z};
            *out=hle_va(v); fprintf(stderr,"[深度] 实际 D16 纹理及清除命令 %ux%u VA=%08X\n",info.width,info.height,*out); RET(0,4);
        }
        RET(E_OUTOFMEMORY,4);
    }
    /* OFFSCREENPLAIN 且无显式格式时继承当前 RGB565 逻辑模式。
     * 仅承诺当前诊断支持的完整 CPU 表面；限制尺寸以防止错误描述耗尽 Guest 堆。 */
    /* 纹理的格式由 Guest 明确声明，不能用宿主显示格式替代。
     * 此处仅接受已验证的 RGB565、单级、无调色板的纹理。 */
    int texture=((desc[1]&~0x10000u)==0x1007 && (desc[26]==0x1800 || desc[26]==0x5000 || desc[26]==0x04005000 || desc[26]==0x1000)
        && desc[18]==32 && desc[19]==0x40 && !desc[20] && desc[21]==16
        && !memcmp(desc+22,rgb565,sizeof(rgb565)) && !desc[25]);
    if (((desc[1]==7 && (desc[26]==0x40 || desc[26]==0x840)) || texture)
        && surface_owner==o && o->mode_bits==16 && !memcmp(o->mode_masks,rgb565,sizeof(rgb565))) {
        bool keyed=texture && (desc[1]&0x10000u);
        if (keyed && (desc[16]>desc[17] || desc[17]>0xffffu)) RET(E_INVALIDARG,4);
        uint32_t w=desc[3],h=desc[2];
        if (!w || !h || w>4096 || h>4096) RET(E_INVALIDARG,4);
        uint32_t pitch=(w*2u+3u)&~3u;
        for (int i=2;i<SURFACE_COUNT;i++) if (!surfaces[i].refs) {
            /* ALLOCONLOAD 表面只建立 COM 身份和尺寸，直到 Load 才分配像素与 GPU 纹理。 */
            bool deferred=texture && (desc[26]&0x04000000u);
            uint32_t *view=hle_alloc(texture?8:4);
            uint16_t *pixels=deferred?NULL:hle_alloc(pitch*h);
            if (!view || (!deferred && !pixels)) {
                if (view) hle_free(view);
                if (pixels) hle_free(pixels);
                RET(E_OUTOFMEMORY,4);
            }
            if (pixels) memset(pixels,0,pitch*h);
            *view=surface_table;
            if (texture) view[1]=texture_table;
            surfaces[i]=(SurfaceView){.view=view,.refs=1,.width=w,.height=h,.pitch=pitch,.pixels=pixels,.cpu_caps=desc[26],.key_valid=keyed,.key_low=keyed?desc[16]:0,.key_high=keyed?desc[17]:0};
            *out=hle_va(view);
            if (deferred) DRAW_TRACE("[Texture2 延迟分配] %ux%u VA=%08X（Load 前无像素存储）\n",w,h,*out);
            DRAW_TRACE("[Surface] RGB565 %s %ux%u pitch=%u VA=%08X\n",texture?"纹理表面":"离屏表面",w,h,pitch,*out); RET(0,4);
        }
        RET(E_OUTOFMEMORY,4);
    }
    if (desc[1]!=0x21 || desc[26]!=0x2218 || desc[5]!=1 || !o->mode_w || !o->mode_h || surface_owner) {
        capture_scene_once();
        hle_fatal("尚不支持该 Surface 请求");
    }
    /* 桌面版用双倍宽高绘制三维场景。原版表面描述和离屏像素测试仍用逻辑尺寸。 */
    unsigned scale=fy_desktop_window()?2:1;
    int width=o->mode_w*scale,height=o->mode_h*scale;
    extern void fy_desktop_render_extent(int *w,int *h);
    fy_desktop_render_extent(&width,&height);
    int rc=fy_gpu_pair_create(&color_pair,width,height);
    if (rc) hle_fatal("CreateSurface GPU 目标创建失败 rc=%d",rc);
    SDL_Window *window=fy_desktop_window();
    if (window && !fy_gpu_pair_claim_window(&color_pair,window)) {
        /* 真实桌面模式不允许静默降级成离屏绘制。 */
        fprintf(stderr,"[交换链] 绑定失败：%s\n",SDL_GetError());
        fy_gpu_pair_destroy(&color_pair);
        hle_fatal("CreateSurface 无法绑定实际窗口");
    }
    if (window) {
        extern void fy_configure_present(SDL_GPUDevice *,SDL_Window *);
        fy_configure_present(color_pair.device,window);
    }
    for (int i=0;i<2;i++) {
        surfaces[i].view=hle_alloc(4);
        if (!surfaces[i].view) {
            for (int j=0;j<i;j++) { hle_free(surfaces[j].view); surfaces[j]=(SurfaceView){0}; }
            fy_gpu_pair_destroy(&color_pair); RET(E_OUTOFMEMORY,4);
        }
        *surfaces[i].view=surface_table; surfaces[i].refs=1;
    }
    surface_owner=o; ++o->refs; *out=hle_va(surfaces[0].view);
    fprintf(stderr,"[Surface] 实际 GPU 主表面=%08X 后缓冲=%08X\n",*out,hle_va(surfaces[1].view));
    RET(0,4);
}
/* Direct3D3 枚举使用原版 252 字节结构。只设置当前已验证的诊断能力，
 * 不宣称已经支持绘制、纹理采样或真实硬件加速。HAL 是 Guest 逻辑设备身份。 */
/* 枚举与 GetCaps 必须共享相同的描述，不能在设备创建后突然增加未经验证的能力。 */
static void fill_d3d_caps(uint32_t *d, bool hardware) {
    memset(d,0,252); d[0]=252;
    if (hardware) {
        d[1]=0x181; d[2]=2; /* RGB 逻辑颜色模型及已验证的颜色、深度格式。 */
        d[39]=0x400; d[40]=depth_supported()?0x400:0;
    }
}
static void d3d_enum(void) {
    DrawObject *o=lookup(A32(0)); uint32_t cb=A32(1), ctx=A32(2);
    if (o!=surface_owner || !color_pair.device || !cb || !recomp_lookup(cb)) RET(E_INVALIDARG,3);
    uint32_t mark=hle_scratch_mark(), hw=hle_scratch(252), sw=hle_scratch(252);
    fill_d3d_caps(hle_ptr(hw),true); fill_d3d_caps(hle_ptr(sw),false);
    static const char name[]="SDL_GPU diagnostic";
    uint32_t args[]={hle_scratch_copy(iid_hal,16),hle_scratch_copy(name,sizeof(name)),
        hle_scratch_copy(name,sizeof(name)),hw,sw,ctx};
    uint32_t result=hle_call_guest(cb,6,args); hle_scratch_release(mark);
    fprintf(stderr,"[D3D3] 原版设备枚举回调=%08X 返回=%u，诊断能力 D16=%d\n",cb,result,depth_supported()); RET(0,3);
}
static void d3d_enum_z(void) {
    DrawObject *o=lookup(A32(0)); const uint8_t *iid=APTR(1); uint32_t cb=A32(2), ctx=A32(3);
    if(o!=surface_owner || !iid || memcmp(iid,iid_hal,16) || !cb || !recomp_lookup(cb)) RET(E_INVALIDARG,4);
    if (!depth_supported()) RET(E_NOTIMPL,4);
    uint32_t mark=hle_scratch_mark(), f=hle_scratch(32); depth_format(hle_ptr(f));
    uint32_t args[]={f,ctx}; uint32_t result=hle_call_guest(cb,2,args); hle_scratch_release(mark);
    fprintf(stderr,"[D3D3] 原版深度格式枚举回调=%08X 返回=%u\n",cb,result); RET(0,4);
}
/* Device3 持有渲染目标引用；真实三角形管线尚未实现，其他方法显式停止。 */
/* 视口仅保存原版 D3DVIEWPORT2 的44字节描述及宿主逻辑归属。
 * 裁剪空间与实际 GPU 尺寸映射留给绘制管线，不把原版逻辑尺寸当成渲染限制。 */
#define VIEWPORT_COUNT 64
#define LIGHT_COUNT 128
/* 光源独立于视口存在，多个视口可以共同持有一个光源的引用。 */
typedef struct { uint32_t *view, refs, desc[20]; bool configured; } Light;
static Light lights[LIGHT_COUNT];
static uint32_t light_table;
static const uint8_t iid_light[16]={0x42,0xc1,0x17,0x44,0xad,0x33,0xcf,0x11,0x81,0x6f,0,0,0xc0,0x20,0x15,0x6e};
typedef struct { uint32_t *view, refs, desc[11]; bool attached, configured; bool lights[LIGHT_COUNT]; } Viewport;
/* 释放视口时也释放其光源引用；光源的初始引用仍归调用方。 */
static uint32_t light_drop(Light *l) {
    uint32_t n=--l->refs;
    if (!n) { hle_free(l->view); *l=(Light){0}; }
    return n;
}
static Viewport viewports[VIEWPORT_COUNT];
static uint32_t viewport_table;
static const uint8_t iid_viewport3[16]={0x61,0x3b,0xab,0xb0,0xd7,0x33,0xd1,0x11,0xa9,0x81,0,0xc0,0x4f,0xd7,0xb1,0x74};
/* 这些是原版固定功能状态的原始 DWORD（包括以位模式传入的浮点值）。
 * 记录状态不等于 GPU 已实现它；真正绘制时必须由管线显式消费或拒绝。 */
#define RENDER_STATE_COUNT 256
#define STAGE_COUNT 8
#define STAGE_STATE_COUNT 32
#define LIGHT_STATE_COUNT 9
static struct {
    uint32_t *view,refs; int target; Viewport *current;
    bool scene_active; /* 场景内连续三维绘制共享一个批次。 */
    uint32_t scene_draws; /* 只统计成功提交的三维绘制，用于显式回读诊断。 */
    int textures[STAGE_COUNT]; /* 每级持有一个 Surface 引用，0 为未绑定。 */
    uint32_t rs[RENDER_STATE_COUNT], ls[LIGHT_STATE_COUNT], ts[STAGE_COUNT][STAGE_STATE_COUNT];
    bool rs_set[RENDER_STATE_COUNT], ls_set[LIGHT_STATE_COUNT], ts_set[STAGE_COUNT][STAGE_STATE_COUNT];
    uint32_t transform[7][16]; bool transform_set[7];
} device3;
/* Guest 句柄必须对应仍存活的对象；失效句柄不得访问已经释放的内存。 */
static Viewport *viewport_find(uint32_t va) {
    for (unsigned i=0;i<VIEWPORT_COUNT;i++) if (viewports[i].refs && va==hle_va(viewports[i].view)) return &viewports[i];
    return NULL;
}
static Viewport *viewport_check(void) {
    Viewport *v=viewport_find(A32(0));
    if (!v) hle_fatal("Viewport3 无效对象 VA=%08X",A32(0));
    return v;
}
static uint32_t viewport_drop(Viewport *v) {
    uint32_t n=--v->refs;
    if (!n) {
        for (unsigned i=0;i<LIGHT_COUNT;i++) if (v->lights[i]) light_drop(&lights[i]);
        hle_free(v->view); *v=(Viewport){0};
    }
    return n;
}
static void viewport_query(void) {
    Viewport *v=viewport_check(); const uint8_t *iid=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0; if (!iid) RET(E_POINTER,3);
    if (memcmp(iid,iid_unknown,16) && memcmp(iid,iid_viewport3,16)) RET(E_NOINTERFACE,3);
    ++v->refs; *out=hle_va(v->view); RET(0,3);
}
static void viewport_addref(void) { Viewport *v=viewport_check(); ++v->refs; RET(v->refs,1); }
static void viewport_release(void) { uint32_t n=viewport_drop(viewport_check()); RET(n,1); }
static void viewport_unsupported(void) { viewport_check(); hle_fatal("Viewport3 方法尚未实现 caller=%08X",g_cur_func); }
/* 光源描述及视口关联在法线顶点绘制时参与方向光计算。 */
static Light *light_find(uint32_t va) {
    for (unsigned i=0;i<LIGHT_COUNT;i++) if (lights[i].refs && va==hle_va(lights[i].view)) return &lights[i];
    return NULL;
}
static Light *light_check(void) {
    Light *l=light_find(A32(0));
    if (!l) hle_fatal("Light 无效对象 VA=%08X",A32(0));
    return l;
}
static void light_query(void) {
    Light *l=light_check(); const uint8_t *iid=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0; if (!iid) RET(E_POINTER,3);
    if (memcmp(iid,iid_unknown,16) && memcmp(iid,iid_light,16)) RET(E_NOINTERFACE,3);
    ++l->refs; *out=hle_va(l->view); RET(0,3);
}
static void light_addref(void) { Light *l=light_check(); ++l->refs; RET(l->refs,1); }
static void light_release(void) { uint32_t n=light_drop(light_check()); RET(n,1); }
static void light_unsupported(void) { light_check(); hle_fatal("Light 方法尚未实现 caller=%08X",g_cur_func); }
static void d3d_create_light(void) {
    DrawObject *o=lookup(A32(0)); uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0; if (o!=surface_owner || A32(2)) RET(E_INVALIDARG,3);
    for (unsigned i=0;i<LIGHT_COUNT;i++) if (!lights[i].refs) {
        uint32_t *v=hle_alloc(4); if (!v) RET(E_OUTOFMEMORY,3);
        *v=light_table; lights[i]=(Light){.view=v,.refs=1}; *out=hle_va(v); RET(0,3);
    }
    RET(E_OUTOFMEMORY,3);
}
/* D3DLIGHT2 为80字节，末尾 DWORD 是标志而非浮点值。当前仅接受该结构。 */
static void light_set(void) {
    Light *l=light_check(); const uint32_t *d=APTR(1);
    if (!d || d[0]!=80 || d[1]<1 || d[1]>5) RET(E_INVALIDARG,2);
    float f[17]; memcpy(f,d+2,sizeof(f));
    for (unsigned i=0;i<17;i++) if (!isfinite(f[i])) RET(E_INVALIDARG,2);
    memcpy(l->desc,d,80); l->configured=true;
    DRAW_TRACE("[Light] 类型=%u 标志=%08X（记录光源描述）\n",d[1],d[19]); RET(0,2);
}
static void light_get(void) {
    Light *l=light_check(); uint32_t *d=APTR(1);
    if (!d || d[0]!=80 || !l->configured) RET(E_INVALIDARG,2);
    memcpy(d,l->desc,80); RET(0,2);
}
static void viewport_add_light(void) {
    Viewport *v=viewport_check(); Light *l=light_find(A32(1));
    if (!l || v->lights[l-lights]) RET(E_INVALIDARG,2);
    v->lights[l-lights]=true; ++l->refs; RET(0,2);
}
static void viewport_delete_light(void) {
    Viewport *v=viewport_check(); Light *l=light_find(A32(1));
    if (!l || !v->lights[l-lights]) RET(E_INVALIDARG,2);
    v->lights[l-lights]=false; light_drop(l); RET(0,2);
}

static void d3d_create_viewport(void) {
    DrawObject *o=lookup(A32(0)); uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (o!=surface_owner || A32(2)) RET(E_INVALIDARG,3);
    for (unsigned i=0;i<VIEWPORT_COUNT;i++) if (!viewports[i].refs) {
        uint32_t *v=hle_alloc(4); if (!v) RET(E_OUTOFMEMORY,3);
        *v=viewport_table; viewports[i]=(Viewport){.view=v,.refs=1}; *out=hle_va(v); RET(0,3);
    }
    RET(E_OUTOFMEMORY,3);
}
/* D3DVIEWPORT2 含有6个 float；通过 memcpy 读取，避免别名及对齐问题。 */
static void viewport_set2(void) {
    Viewport *v=viewport_check(); const uint32_t *d=APTR(1);
    if (!d || d[0]!=44 || !d[3] || !d[4]) RET(E_INVALIDARG,2);
    float f[6]; memcpy(f,d+5,sizeof(f));
    for (unsigned i=0;i<6;i++) if (!isfinite(f[i])) RET(E_INVALIDARG,2);
    if (f[2]<=0 || f[3]<=0 || f[4]<0 || f[5]>1 || f[4]>f[5]) RET(E_INVALIDARG,2);
    if (v->attached && (d[1]>surface_owner->mode_w || d[2]>surface_owner->mode_h ||
        d[3]>surface_owner->mode_w-d[1] || d[4]>surface_owner->mode_h-d[2])) RET(E_INVALIDARG,2);
    memcpy(v->desc,d,44); v->configured=true;
    fprintf(stderr,"[Viewport3] 逻辑矩形=%u,%u %ux%u 裁剪=%g,%g %gx%g 深度=%g..%g\n",d[1],d[2],d[3],d[4],f[0],f[1],f[2],f[3],f[4],f[5]); RET(0,2);
}
static void viewport_get2(void) {
    Viewport *v=viewport_check(); uint32_t *d=APTR(1);
    if (!d || d[0]!=44 || !v->configured) RET(E_INVALIDARG,2);
    memcpy(d,v->desc,44); RET(0,2);
}
/* Clear2 的32位 ABI：this、矩形数、矩形指针、标志、ARGB、浮点深度位模式、模板值。
 * 当前只接收整目标矩形；局部清除需要专门的 GPU 绘制路径，不能扩大为整面清除。 */
static void viewport_clear2(void) {
    Viewport *v=viewport_check();
    uint32_t count=A32(1), flags=A32(3), argb=A32(4), zbits=A32(5);
    const int32_t *r=APTR(2);
    float z; memcpy(&z,&zbits,sizeof(z));
    if (!device3.refs || !v->attached || !v->configured || !color_pair.device ||
        device3.target!=1 || !count || !r || !flags || (flags&~3u) ||
        ((flags&2u) && (!isfinite(z) || z<0 || z>1))) RET(E_INVALIDARG,7);
    /* 必须完全覆盖逻辑颜色目标；任何局部请求都明确停止，待实现后再推进。 */
    if (count!=1 || r[0]!=0 || r[1]!=0 || r[2]!=(int32_t)surface_owner->mode_w ||
        r[3]!=(int32_t)surface_owner->mode_h)
        hle_fatal("Clear2 局部矩形尚未支持 count=%u rect=%d,%d,%d,%d caller=%08X",
                  count,r[0],r[1],r[2],r[3],g_cur_func);
    int zi=surfaces[device3.target].depth_attachment;
    if ((flags&2u) && (zi<=0 || zi>=SURFACE_COUNT || !surfaces[zi].depth)) RET(E_INVALIDARG,7);
    /* 仅清除请求中的附件；未选中的颜色或深度资源保持原有内容。 */
    SDL_GPUColorTargetInfo color={.texture=color_pair.targets[device3.target],
        .clear_color={(float)((argb>>16)&255)/255.0f,(float)((argb>>8)&255)/255.0f,
                      (float)(argb&255)/255.0f,(float)(argb>>24)/255.0f},
        .load_op=SDL_GPU_LOADOP_CLEAR,.store_op=SDL_GPU_STOREOP_STORE};
    SDL_GPUDepthStencilTargetInfo depth={.texture=(flags&2u)?surfaces[zi].depth:NULL,
        .clear_depth=z,.load_op=SDL_GPU_LOADOP_CLEAR,.store_op=SDL_GPU_STOREOP_STORE,
        .stencil_load_op=SDL_GPU_LOADOP_DONT_CARE,.stencil_store_op=SDL_GPU_STOREOP_DONT_CARE};
    flush_scene();
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(color_pair.device);
    if (!cmd) hle_fatal("Clear2 获取 GPU 命令失败：%s",SDL_GetError());
    SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,(flags&1u)?&color:NULL,
        (flags&1u)?1:0,(flags&2u)?&depth:NULL);
    if (!pass) { SDL_CancelGPUCommandBuffer(cmd); hle_fatal("Clear2 GPU 通道失败：%s",SDL_GetError()); }
    SDL_EndGPURenderPass(pass);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) hle_fatal("Clear2 GPU 提交失败：%s",SDL_GetError());
    DRAW_TRACE("[Clear2 GPU] flags=%u ARGB=%08X depth=%g rect=%d,%d,%d,%d\n",
            flags,argb,z,r[0],r[1],r[2],r[3]);
    RET(0,7);
}
static uint32_t device_table;
static void device_check(void) { if (!device3.refs || A32(0)!=hle_va(device3.view)) hle_fatal("Device3 无效对象"); }
/* Material3 保存原版80字节 D3DMATERIAL，并为当前 Device3 分配稳定的不透明编号。
 * 绘制时根据当前材质句柄读取颜色，CPU 诊断光照暂不计算镜面高光。 */
/* 场景材质数量由资产决定，不能用固定上限阻止原版创建对象。
 * 宿主记录可扩容；Guest 只持有独立分配的虚表视图，扩容不会改变其地址。 */
static struct Material { uint32_t *view, refs, data[20], handle; bool configured; } *materials;
static size_t material_capacity;
static size_t material_live;
static bool material_grow(void) {
    /* 按倍数增长并检查乘法溢出。失败时保留旧表和全部对象。 */
    size_t next = material_capacity ? material_capacity * 2 : 128;
    if (next <= material_capacity || next > SIZE_MAX / sizeof(*materials)) return false;
    struct Material *grown = realloc(materials, next * sizeof(*materials));
    if (!grown) return false;
    memset(grown + material_capacity, 0, (next - material_capacity) * sizeof(*grown));
    materials = grown;
    fprintf(stderr,"[材质池] 扩容 %zu -> %zu，存活=%zu\n",material_capacity,next,material_live);
    material_capacity = next;
    return true;
}
static uint32_t material_table, next_material_handle=1;
static const uint8_t iid_material3[16]={0xf4,0x46,0x9c,0xca,0xc5,0xd3,0xd1,0x11,0xb7,0x5a,0,0x60,8,0x52,0xb3,0x12};
static struct Material *material_check(void) {
    for (size_t i=0;i<material_capacity;i++) if (materials[i].refs && A32(0)==hle_va(materials[i].view)) return &materials[i];
    hle_fatal("Material3 无效对象 VA=%08X",A32(0)); return NULL;
}
static void material_query(void) {
    struct Material *m=material_check(); const uint8_t *iid=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0; if (!iid) RET(E_POINTER,3);
    if (memcmp(iid,iid_unknown,16) && memcmp(iid,iid_material3,16)) RET(E_NOINTERFACE,3);
    ++m->refs; *out=hle_va(m->view); RET(0,3);
}
static void material_addref(void) { struct Material *m=material_check(); ++m->refs; RET(m->refs,1); }
static void material_release(void) {
    struct Material *m=material_check(); uint32_t n=--m->refs;
    if (!n) {
        hle_free(m->view); *m=(struct Material){0};
        --material_live;
        /* 没有任何材质引用时归还宿主表；编号仍保持单调，避免旧句柄复用。 */
        if (!material_live) { free(materials); materials=NULL; material_capacity=0; }
    }
    RET(n,1);
}
static void d3d_create_material(void) {
    DrawObject *o=lookup(A32(0)); uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (o!=surface_owner || A32(2)) RET(E_INVALIDARG,3);
    /* 找到空闲槽；只有全部槽占用才扩容。Guest 分配失败时不登记对象。 */
    size_t i=0;
    while (i<material_capacity && materials[i].refs) ++i;
    if (i==material_capacity && !material_grow()) RET(E_OUTOFMEMORY,3);
    uint32_t *v=hle_alloc(4); if (!v) RET(E_OUTOFMEMORY,3);
    *v=material_table; materials[i]=(struct Material){.view=v,.refs=1};
    ++material_live; *out=hle_va(v); RET(0,3);
}
static void material_set(void) {
    struct Material *m=material_check(); const uint32_t *data=APTR(1);
    if (!data || data[0]!=80) RET(E_INVALIDARG,2);
    /* 四组 RGBA 与高光指数共17个浮点值；保留原版数据的精度和位模式。 */
    float f[17]; memcpy(f,data+1,sizeof(f));
    for (unsigned i=0;i<17;i++) if (!isfinite(f[i])) RET(E_INVALIDARG,2);
    memcpy(m->data,data,80); m->configured=true; RET(0,2);
}
static void material_get(void) {
    struct Material *m=material_check(); uint32_t *out=APTR(1);
    if (!out || out[0]!=80 || !m->configured) RET(E_INVALIDARG,2);
    memcpy(out,m->data,80); RET(0,2);
}
static void material_handle(void) {
    struct Material *m=material_check(); uint32_t *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (!device3.refs || A32(1)!=hle_va(device3.view)) RET(E_INVALIDARG,3);
    if (!m->handle) {
        if (!next_material_handle) RET(E_OUTOFMEMORY,3);
        m->handle=next_material_handle++;
    }
    *out=m->handle; RET(0,3);
}
/* 仅登记实际观察到或已明确恢复的状态编号，未知状态停止以便后续核对。 */
static bool known_render_state(uint32_t state) {
    switch (state) {
        case 2: case 4: case 7: case 8: case 9: case 14: case 15: case 19: case 20:
        case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 28: case 29:
        case 34: case 41: case 48: return true; /* RANGEFOGENABLE：仅记录，着色器尚未消费。 */
        default: return false;
    }
}
static void device_set_rs(void) {
    device_check(); uint32_t state=A32(1), value=A32(2);
    if (!known_render_state(state)) hle_fatal("Device3.SetRenderState 未知状态 %u 值=%08X",state,value);
    device3.rs[state]=value; device3.rs_set[state]=true;
    DRAW_TRACE("[RenderState] %u=%08X（逻辑记录）\n",state,value); RET(0,3);
}
static void device_get_rs(void) {
    device_check(); uint32_t state=A32(1), *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    if (!known_render_state(state) || !device3.rs_set[state]) RET(E_NOTIMPL,3);
    *out=device3.rs[state]; RET(0,3);
}
static void device_set_ls(void) {
    device_check(); uint32_t state=A32(1), value=A32(2);
    if (state<1 || state>=LIGHT_STATE_COUNT) hle_fatal("Device3.SetLightState 未知状态 %u 值=%08X",state,value);
    if (state==1 && value) {
        bool found=false;
        for (size_t i=0;i<material_capacity;i++) found|=materials[i].refs && materials[i].handle==value;
        if (!found) RET(E_INVALIDARG,3);
    }
    device3.ls[state]=value; device3.ls_set[state]=true;
    DRAW_TRACE("[LightState] %u=%08X（逻辑记录）\n",state,value); RET(0,3);
}
static void device_get_ls(void) {
    device_check(); uint32_t state=A32(1), *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    if (state<1 || state>=LIGHT_STATE_COUNT || !device3.ls_set[state]) RET(E_NOTIMPL,3);
    *out=device3.ls[state]; RET(0,3);
}
static bool known_stage_state(uint32_t state) {
    switch (state) {
        case 1: case 2: case 3: case 4: case 5: case 6: case 12: case 16: case 17: case 18: return true;
        default: return false;
    }
}
static void device_set_ts(void) {
    device_check(); uint32_t stage=A32(1), state=A32(2), value=A32(3);
    if (stage>=STAGE_COUNT) RET(E_INVALIDARG,4);
    if (!known_stage_state(state)) hle_fatal("Device3.SetTextureStageState 未知状态 %u 值=%08X",state,value);
    device3.ts[stage][state]=value; device3.ts_set[stage][state]=true;
    DRAW_TRACE("[TextureStageState] stage=%u state=%u value=%08X（逻辑记录）\n",stage,state,value); RET(0,4);
}
static void device_get_ts(void) {
    device_check(); uint32_t stage=A32(1), state=A32(2), *out=APTR(3);
    if (!out) RET(E_POINTER,4);
    if (stage>=STAGE_COUNT) RET(E_INVALIDARG,4);
    if (!known_stage_state(state) || !device3.ts_set[stage][state]) RET(E_NOTIMPL,4);
    *out=device3.ts[stage][state]; RET(0,4);
}
static float movement_view[16],movement_view_projection[16];
static bool movement_view_pending,movement_view_ready;

void fy_invalidate_movement_view(void) {
    movement_view_pending=false;
    movement_view_ready=false;
}

void fy_exploration_view(uint32_t matrix) {
    if (!color_pair.window) return;
    memcpy(movement_view,hle_ptr(matrix),sizeof(movement_view));
    movement_view_pending=true;
}

/* 在角色脚下计算地面 X/Y 每移动一小步所产生的屏幕位移，再反解按键方向。 */
bool fy_screen_movement(const float position[3],int right,int up,float direction[2]) {
    if (!movement_view_ready) return false;
    const float *m=movement_view_projection;
    float x=position[0],y=position[1],z=position[2];
    float w=x*m[3]+y*m[7]+z*m[11]+m[15];
    float sx=0,sy=0;
    if (isfinite(w) && w>0.0001f) {
        float px=(x*m[0]+y*m[4]+z*m[8]+m[12])/w;
        float py=(x*m[1]+y*m[5]+z*m[9]+m[13])/w;
        /* 近距离镜头可能把角色脚下裁出画面。此时按视口中心换算，避免除以接近零的深度。 */
        if (fabsf(px)<=1 && fabsf(py)<=1) { sx=px; sy=py; }
    }
    /* 保持屏幕像素的横纵比例，斜按时沿屏幕上的对角方向前进。 */
    float ax=m[0]-sx*m[3], bx=m[4]-sx*m[7];
    float ay=m[1]-sy*m[3], by=m[5]-sy*m[7];
    float det=ax*by-bx*ay;
    if (!isfinite(det) || fabsf(det)<=1e-6f*hypotf(ax,bx)*hypotf(ay,by)) {
        /* 看向地平线时，屏幕中心的上下投影可能退化，用镜头前向补足地面方向。 */
        float rx=movement_view[0],ry=movement_view[4];
        float length=hypotf(rx,ry);
        if (!(length>0.0001f)) return false;
        float sign=ry*m[3]-rx*m[7]<0?-1.0f:1.0f;
        direction[0]=(right*rx+up*ry*sign)/length;
        direction[1]=(right*ry-up*rx*sign)/length;
        return true;
    }
    float screen_x=right*(float)surface_owner->mode_h/surface_owner->mode_w;
    direction[0]=(by*screen_x-bx*up)/det;
    direction[1]=(ax*up-ay*screen_x)/det;
    return isfinite(direction[0]) && isfinite(direction[1]);
}

/* 原版 D3DMATRIX 为16个32位浮点数，原样保留行列顺序，绘制时再映射至 shader。
 * 仅支持 SDK 定义的 WORLD/VIEW/PROJECTION/WORLD1..3（1..6），未知类型明确拒绝。 */
static void device_set_transform(void) {
    device_check(); uint32_t type=A32(1); const void *in=APTR(2);
    if (!in || type<1 || type>6) RET(E_INVALIDARG,3);
    float f[16]; memcpy(f,in,sizeof(f));
    for (unsigned i=0;i<16;i++) if (!isfinite(f[i])) RET(E_INVALIDARG,3);
    memcpy(device3.transform[type],in,64); device3.transform_set[type]=true;
    DRAW_TRACE("[Transform] type=%u（逻辑记录）\n",type); RET(0,3);
}
static void device_get_transform(void) {
    device_check(); uint32_t type=A32(1); void *out=APTR(2);
    if (!out || type<1 || type>6) RET(E_INVALIDARG,3);
    if (!device3.transform_set[type]) RET(E_NOTIMPL,3);
    memcpy(out,device3.transform[type],64); RET(0,3);
}
static void device_get_caps(void) {
    device_check(); uint32_t *hw=APTR(1), *sw=APTR(2);
    if ((!hw && !sw) || (hw && hw[0]!=252) || (sw && sw[0]!=252)) RET(E_INVALIDARG,3);
    if (hw) fill_d3d_caps(hw,true);
    if (sw) fill_d3d_caps(sw,false);
    RET(0,3);
}

static void device_query(void) {
    device_check(); uint32_t *out=APTR(2); const uint8_t *iid=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0; if(!iid) RET(E_POINTER,3);
    if(memcmp(iid,iid_unknown,16) && memcmp(iid,iid_device3,16)) RET(E_NOINTERFACE,3);
    ++device3.refs; *out=hle_va(device3.view); RET(0,3);
}
static void device_addref(void) { device_check(); ++device3.refs; RET(device3.refs,1); }
static void device_release(void) {
    device_check(); uint32_t n=--device3.refs;
    if(!n) {
        /* Device3 持有已添加视口的引用；销毁时解除归属，再释放颜色/深度目标。 */
        device3.current=NULL;
        flush_scene();
        scene_renderer.recording=false;
        device3.scene_active=false;
        /* 材质可以比设备存活更久，但旧设备的材质编号必须失效。 */
        for (size_t i=0;i<material_capacity;i++) materials[i].handle=0;
        for (unsigned i=0;i<VIEWPORT_COUNT;i++) if (viewports[i].attached) {
            viewports[i].attached=false; viewport_drop(&viewports[i]);
        }
        /* 释放各级纹理引用后才释放目标，避免设备资源提前被销毁。 */
        for (unsigned i=0;i<STAGE_COUNT;i++) if (device3.textures[i]) {
            surface_drop(device3.textures[i]); device3.textures[i]=0;
        }
        surface_drop(device3.target); hle_free(device3.view); device3.view=NULL;
    }
    RET(n,1);
}
static void device_add_viewport(void) {
    device_check(); Viewport *v=viewport_find(A32(1));
    if (!v || v->attached) RET(E_INVALIDARG,2);
    if (v->configured && (v->desc[1]>surface_owner->mode_w || v->desc[2]>surface_owner->mode_h ||
        v->desc[3]>surface_owner->mode_w-v->desc[1] || v->desc[4]>surface_owner->mode_h-v->desc[2])) RET(E_INVALIDARG,2);
    v->attached=true; ++v->refs; RET(0,2);
}
static void device_delete_viewport(void) {
    device_check(); Viewport *v=viewport_find(A32(1));
    if (!v || !v->attached) RET(E_INVALIDARG,2);
    if (device3.current==v) device3.current=NULL;
    v->attached=false; viewport_drop(v); RET(0,2);
}
static void device_set_viewport(void) {
    device_check(); Viewport *v=viewport_find(A32(1));
    if (!v || !v->attached || !v->configured) RET(E_INVALIDARG,2);
    device3.current=v; RET(0,2);
}
static void device_get_viewport(void) {
    device_check(); uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,2);
    *out=0; if (!device3.current) RET(E_INVALIDARG,2);
    ++device3.current->refs; *out=hle_va(device3.current->view); RET(0,2);
}
/* 只公布已实际实现转换与上传的 RGB565 逻辑格式。原版回调决定接受与否，
 * 不伪造游戏的选择结果，也不宣称支持调色板、Alpha 或未验证的格式。 */
static void device_enum_textures(void) {
    device_check(); uint32_t cb=A32(1), ctx=A32(2);
    if (!cb || !recomp_lookup(cb)) RET(E_INVALIDARG,3);
    if (!SDL_GPUTextureSupportsFormat(color_pair.device,SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            SDL_GPU_TEXTURETYPE_2D,SDL_GPU_TEXTUREUSAGE_SAMPLER)) RET(E_NOTIMPL,3);
    uint32_t mark=hle_scratch_mark(), fmt=hle_scratch(32);
    uint32_t *f=hle_ptr(fmt); memset(f,0,32); f[0]=32; f[1]=0x40; f[3]=16;
    memcpy(f+4,rgb565,sizeof(rgb565));
    uint32_t args[]={fmt,ctx}; uint32_t result=hle_call_guest(cb,2,args);
    hle_scratch_release(mark);
    fprintf(stderr,"[D3D3] EnumTextureFormats RGB565 回调=%08X 返回=%u\n",cb,result); RET(0,3);
}
/* 绑定纹理时保留 COM 引用，并确保该纹理具有真实 GPU 采样资源。
 * 色键上传保留原始 RGB，同时以 Alpha 标记透明采样。
 * 此处只建立绑定状态，不声称 GPU 已经执行三维采样或绘制。 */
static void device_set_texture(void) {
    device_check(); uint32_t stage=A32(1), va=A32(2);
    if (stage>=STAGE_COUNT) RET(E_INVALIDARG,3);
    int next=va?texture_index(va):0, old=device3.textures[stage];
    if (next<0) RET(E_INVALIDARG,3);
    bool uploaded=false;
    if (next) {
        SurfaceView *t=&surfaces[next];
        if (t->locked || t->dc || !t->pixels) RET(E_INVALIDARG,3);
        if (!t->sprite || t->sprite_dirty || t->sprite_keyed!=t->key_valid) {
            /* 创建并上传后才替换旧纹理，失败时不改变原绑定或旧资源。 */
            SDL_GPUTexture *gpu=fy_gpu_texture_create(color_pair.device,t->width,t->height);
            if (!gpu) RET(E_OUTOFMEMORY,3);
            if (!fy_gpu_texture_upload_keyed(&color_pair,gpu,t->width,t->height,
                SDL_PIXELFORMAT_RGB565,t->pixels,t->pitch,t->key_valid,t->key_low,t->key_high)) {
                SDL_ReleaseGPUTexture(color_pair.device,gpu); RET(E_NOTIMPL,3);
            }
            if (t->sprite) {
                flush_scene();
                SDL_ReleaseGPUTexture(color_pair.device,t->sprite);
            }
            t->sprite=gpu; t->sprite_dirty=0; t->sprite_keyed=t->key_valid; uploaded=true;
        }
    }
    /* 重复绑定同一对象不改变引用；替换时先取得新引用再释放旧引用。 */
    if (next!=old) {
        if (next) ++surfaces[next].refs;
        device3.textures[stage]=next;
        if (old) surface_drop(old);
    }
    DRAW_TRACE("[Device3 SetTexture] stage=%u VA=%08X upload=%u（逻辑绑定）\n",stage,va,uploaded);
    RET(0,3);
}
static void device_get_texture(void) {
    device_check(); uint32_t stage=A32(1), *out=APTR(2);
    if (!out) RET(E_POINTER,3);
    *out=0;
    if (stage>=STAGE_COUNT) RET(E_INVALIDARG,3);
    int i=device3.textures[stage];
    if (i) { ++surfaces[i].refs; *out=hle_va(surfaces[i].view+1); }
    RET(0,3);
}
/* 场景生命周期独立于 GPU Render Pass。当前允许空场景，
 * 因为旧接口允许在场景中切换状态及视口；绘制接口仍需真实实现。
 * 重复开始或未开始就结束属于错误调用，不改变已有场景状态。 */
/* 菜单可能长时间没有 Flip，消息循环可以在场景外安全地调整并呈现当前帧。 */
bool fy_fullscreen_switch_ready(void) {
    return color_pair.window && color_pair.presented && !device3.scene_active;
}
void fy_present_after_fullscreen_switch(void) {
    if (!fy_gpu_pair_present(&color_pair))
        fprintf(stderr,"[显示配置] 切换后呈现失败：%s\n",SDL_GetError());
}

static void device_begin_scene(void) {
    device_check();
    if (device3.scene_active) RET(D3DERR_SCENE_IN_SCENE,1);
    flush_sprites();
    scene_renderer.recording=true;
    device3.scene_active=true;
    device3.scene_draws=0;
    DRAW_TRACE("[Scene] BeginScene caller=%08X（逻辑生命周期）\n",g_cur_func);
    RET(0,1);
}
/* 仅在用户显式设置路径时捕获一张已经提交的部分场景。
 * 不覆盖旧文件，正常帧循环没有 Fence 等待或像素回读。 */
static void capture_scene_once(void) {
    static bool attempted;
    const char *path=getenv("FY_CAPTURE_3D");
    if (attempted || !path || !*path || !device3.scene_draws) return;
    attempted=true;
    flush_scene();
    bool ok=fy_gpu_pair_capture_ppm(&color_pair,device3.target,path);
    fprintf(stderr,"[三维回读诊断] draws=%u capture=%s\n",device3.scene_draws,ok?"通过":"失败");
}
static void device_end_scene(void) {
    device_check();
    if (!device3.scene_active) RET(D3DERR_SCENE_NOT_IN_SCENE,1);
    flush_scene();
    capture_scene_once();
    if(device3.scene_draws) scene_completed_since_flip=true;
    scene_renderer.recording=false;
    device3.scene_active=false;
    DRAW_TRACE("[Scene] EndScene caller=%08X（逻辑生命周期）\n",g_cur_func);
    RET(0,1);
}
/* LVERTEX 与 GPU 模块共用同一32位输入布局；独立验证索引和数值。 */
typedef FYLitVertex GuestLitVertex;
_Static_assert(sizeof(GuestLitVertex)==32,"LVERTEX 必须为32字节");
static bool draw_shape_valid(uint32_t prim,uint32_t fvf,uint32_t vaddr,uint32_t nv,
                             uint32_t iaddr,uint32_t ni) {
    /* 只检查数量、对齐和地址算术；不声称能检查 Guest 堆对象的实际分配长度。 */
    return prim==4 && (fvf==0x1e2 || fvf==0x112 || fvf==0x1c4) && nv && nv<=65535u && ni && !(ni%3u)
        && ni<=65535u*3u && vaddr && !(vaddr&3u) && iaddr && !(iaddr&1u)
        && (uint64_t)vaddr+(uint64_t)nv*sizeof(GuestLitVertex)<=0x100000000ull
        && (uint64_t)iaddr+(uint64_t)ni*sizeof(uint16_t)<=0x100000000ull;
}
static bool draw_data_valid(const GuestLitVertex *v,uint32_t nv,
                            const uint16_t *idx,uint32_t ni,uint32_t *max_index) {
    /* 顶点和索引是已映射的 Guest 调用数据；先检查索引，再验证顶点浮点值。
     * 不修改原始数据，不将保留字段或颜色 DWORD 当作浮点数读取。 */
    *max_index=0;
    for (uint32_t j=0;j<ni;j++) {
        if (idx[j]>=nv) return false;
        if (idx[j]>*max_index) *max_index=idx[j];
    }
    for (uint32_t j=0;j<nv;j++) {
        if (!isfinite(v[j].x) || !isfinite(v[j].y) || !isfinite(v[j].z) ||
            !isfinite(v[j].u) || !isfinite(v[j].v)) return false;
    }
    return true;
}
/* 可选裁剪诊断：统计每个三角形是否完全处于同一齐次裁剪面之外。
 * 这是 CPU 参考分类，不代表 GPU 实际像素覆盖，也不修改顶点或渲染状态。 */
static void trace_clip(const float m[16],const FYLitVertex *v,const uint16_t *idx,uint32_t ni) {
    /* 环境开关只在首次绘制读取，避免每笔绘制都进入运行库查询。 */
    static int enabled=-1;
    if (enabled<0) {
        const char *value=getenv("FY_TRACE_SCENE_CLIP");
        enabled=value && !strcmp(value,"1");
    }
    if (!enabled) return;
    uint32_t outside=0,inside=0,partial=0,planes[6]={0};
    for(uint32_t i=0;i<ni;i+=3) {
        unsigned both=63,any=0;
        for(unsigned k=0;k<3;k++) {
            const FYLitVertex *p=&v[idx[i+k]];
            float c[4];
            for(unsigned j=0;j<4;j++) c[j]=p->x*m[j]+p->y*m[4+j]+p->z*m[8+j]+m[12+j];
            unsigned mask=(c[0]<-c[3]?1u:0)|(c[0]>c[3]?2u:0)|
                (c[1]<-c[3]?4u:0)|(c[1]>c[3]?8u:0)|(c[2]<0?16u:0)|(c[2]>c[3]?32u:0);
            both&=mask; any|=mask;
        }
        if(both) {
            ++outside;
            for(unsigned j=0;j<6;j++) if(both&(1u<<j)) ++planes[j];
        }
        else if(!any) ++inside;
        else ++partial;
    }
    fprintf(stderr,"[三维裁剪诊断] 三角形=%u 同面外=%u 完全内=%u 其他=%u（不含深度及剔除）\n",ni/3,outside,inside,partial);
    /* 同一三角形可能在多个平面外；统计仅用于定位摄像机或变换问题。 */
    fprintf(stderr,"[裁剪平面] 左=%u 右=%u 下=%u 上=%u 近=%u 远=%u\n",planes[0],planes[1],planes[2],planes[3],planes[4],planes[5]);
}

/* 首场景矩阵诊断只记录输入，不替换摄像机、材质或深度状态。
 * 保留十六进制浮点值，便于离线精确比较原版矩阵与顶点。 */
static void trace_scene_inputs(uint32_t fvf,const float matrices[3][16],const FYLitVertex *vertices,
                               uint32_t nv,const FYSceneState *state) {
    if (scene_flip_count || device3.scene_draws>=64) return;
    const char *enabled=getenv("FY_TRACE_SCENE_INPUTS");
    if(!enabled || strcmp(enabled,"1")) return;
    fprintf(stderr,"[场景输入] draw=%u fvf=%X viewport=%g,%g,%g,%g depth=%g,%g state=%u/%u/%u cull=%u\n",
        device3.scene_draws+1,fvf,state->viewport.x,state->viewport.y,state->viewport.w,state->viewport.h,
        state->viewport.min_depth,state->viewport.max_depth,state->z_enable,state->z_write,state->z_func,state->cull);
    for(unsigned k=0;k<3;k++) {
        fprintf(stderr,"[场景矩阵] type=%u",k+1);
        for(unsigned j=0;j<16;j++) fprintf(stderr," %a",(double)matrices[k][j]);
        fputc('\n',stderr);
    }
    /* 保留位置范围及第一个顶点；不导出完整原版模型。 */
    float lo[3]={vertices[0].x,vertices[0].y,vertices[0].z};
    float hi[3]={lo[0],lo[1],lo[2]};
    for(uint32_t k=0;k<nv;k++) {
        float v[3]={vertices[k].x,vertices[k].y,vertices[k].z};
        for(unsigned j=0;j<3;j++) { lo[j]=fminf(lo[j],v[j]); hi[j]=fmaxf(hi[j],v[j]); }
    }
    fprintf(stderr,"[场景顶点范围] min=%a,%a,%a max=%a,%a,%a\n",
        (double)lo[0],(double)lo[1],(double)lo[2],(double)hi[0],(double)hi[1],(double)hi[2]);
}

/* 原版用同一个入口画整屏渐变和对白框。只有覆盖逻辑画面四角的纯色四边形
 * 才映射到整个渲染目标，保留原有颜色、透明度、深度和绘制顺序。 */
static bool full_screen_overlay(const GuestLitVertex *vertices,uint32_t width,uint32_t height) {
    unsigned corners=0;
    for (unsigned i=0;i<4;i++) {
        const GuestLitVertex *v=&vertices[i];
        if ((v->x!=0 && v->x!=(float)width) || (v->y!=0 && v->y!=(float)height) ||
            v->diffuse!=vertices[0].diffuse)
            return false;
        corners|=1u<<((v->x!=0)+2u*(v->y!=0));
    }
    return corners==15;
}

static void device_draw_indexed(void) {
    device_check();
    uint32_t prim=A32(1),fvf=A32(2),va=A32(3),nv=A32(4),ia=A32(5),ni=A32(6),flags=A32(7);
    if (!device3.scene_active) RET(D3DERR_SCENE_NOT_IN_SCENE,8);
    DRAW_TRACE("[DrawIndexedPrimitive] caller=%08X prim=%u FVF=%08X vertices=%u indices=%u flags=%08X texture0=%d\n",
        g_cur_func,prim,fvf,nv,ni,flags,device3.textures[0]);
    if (prim!=4 || (fvf!=0x1e2 && fvf!=0x112 && fvf!=0x1c4)) {
        capture_scene_once();
        hle_fatal("DrawIndexedPrimitive 未支持的拓扑或 FVF");
    }
    if (!draw_shape_valid(prim,fvf,va,nv,ia,ni)) RET(E_INVALIDARG,8);
    uint32_t max_index;
    if (!draw_data_valid(hle_ptr(va),nv,hle_ptr(ia),ni,&max_index)) RET(E_INVALIDARG,8);
    DRAW_TRACE("[DrawIndexedPrimitive ABI] stride=32 index=16bit triangles=%u max_index=%u 数据检查通过\n",ni/3,max_index);
    /* 当前执行已确认的单纹理及无纹理场景，支持源色键、预光照和方向光法线顶点。
     * 解绑纹理后，阶段0的颜色取漫反射，不再采样；其他固定功能状态仍须验证。
     * 未恢复的状态不得被默默忽略，否则会出现难以定位的图形错误。 */
    uint32_t *rs=device3.rs, *ts=device3.ts[0];
    int ti=device3.textures[0],zi=surfaces[device3.target].depth_attachment;
    Viewport *v=device3.current;
    /* D3DDP_DONOTCLIP 是旧设备的裁剪优化提示。现代 GPU 仍保留硬件裁剪，
     * 防止穿过视锥的异常几何破坏画面；其他未知绘制标志继续拒绝。 */
    if ((flags & ~0x14u) || !v || !v->configured || device3.target!=1 || !zi ||
        (ti && (!surfaces[ti].sprite || surfaces[ti].sprite_dirty || surfaces[ti].sprite_keyed!=surfaces[ti].key_valid)) ||
        !surfaces[zi].depth || rs[15] || (rs[27] && (rs[19]!=5 || rs[20]!=6) && ((rs[19]!=1 && rs[19]!=2) || rs[20]!=4) && ((rs[19]!=2 && rs[19]!=3 && rs[19]!=5) || rs[20]!=2)) || (rs[28] && device3.ls[4]) || rs[48] ||
        (rs[8] && rs[8]!=3) || (rs[9] && rs[9]!=2) ||
        ts[1]!=4 || ts[2]!=2 || ts[3]!=0 || ts[4]!=3 || ts[5]!=2 || ts[6]!=0)
    {
        /* 同样启用混合时，源与目标系数可以不同。失败时保留所有未在原摘要中显示的条件。 */
        if (rs[28]) fprintf(stderr,"[雾] 颜色=%08X 模式=%u 起止=%08X/%08X 密度=%08X 镜面=%08X\n",
            rs[34],device3.ls[4],device3.ls[5],device3.ls[6],device3.ls[7],((GuestLitVertex*)hle_ptr(va))->specular);
        fprintf(stderr,"[场景状态] caller=%08X FVF=%X src=%u dst=%u fill=%u shade=%u rs48=%u target=%d dirty=%d keyed=%d key=%d\n",
            g_cur_func,fvf,rs[19],rs[20],rs[8],rs[9],rs[48],device3.target,
            ti?surfaces[ti].sprite_dirty:0,ti?surfaces[ti].sprite_keyed:0,ti?surfaces[ti].key_valid:0);
        hle_fatal("DrawIndexedPrimitive 尚未支持的场景状态 flags=%X tex=%d z=%d blend=%u alpha=%u fog=%u spec=%u stage=%u/%u/%u/%u/%u/%u",
                  flags,ti,zi,rs[27],rs[15],rs[28],rs[29],ts[1],ts[2],ts[3],ts[4],ts[5],ts[6]);
    }
    /* 原版切换场景会先打开雾开关。距离模式仍为 NONE 时没有可用的距离公式，
     * 单独记录顶点雾输入，不能把零系数直接解释为整屏雾色。 */
    if (rs[28]) {
        static unsigned seen;
        unsigned bit=fvf==0x1e2?1:fvf==0x112?2:4;
        if (!(seen&bit)) {
            seen|=bit;
            fprintf(stderr,"[雾] 模式=NONE FVF=%X 颜色=%08X 首点镜面=%08X\n",fvf,rs[34],((GuestLitVertex *)hle_ptr(va))->specular);
        }
    }
    for (unsigned stage=1;stage<STAGE_COUNT;stage++)
        if (device3.textures[stage] || (device3.ts_set[stage][1] && device3.ts[stage][1]!=1))
            hle_fatal("DrawIndexedPrimitive 尚未支持多纹理阶段");
    float clip[6]; memcpy(clip,v->desc+5,sizeof(clip));
    if (clip[0]!=-1 || clip[1]!=1 || clip[2]!=2 || clip[3]!=2)
        hle_fatal("DrawIndexedPrimitive 尚未支持非标准裁剪范围");
    float matrices[3][16],mvp[16];
    for (unsigned k=0;k<3;k++) {
        if (!device3.transform_set[k+1]) hle_fatal("DrawIndexedPrimitive 缺少变换矩阵 %u",k+1);
        memcpy(matrices[k],device3.transform[k+1],64);
    }
    if (fvf==0x1c4) {
        /* TLVERTEX 已经是逻辑屏幕坐标。反算视口，避免把二维矩形再次乘以摄像机矩阵。
         * 无纹理平面不依赖透视纹理插值，颜色和深度沿用原版顶点。 */
        float w=v->desc[3],h=v->desc[4],range=clip[5]-clip[4];
        if (w<=0 || h<=0 || range<=0) RET(E_INVALIDARG,8);
        float screen[16]={2/w,0,0,0, 0,-2/h,0,0, 0,0,1/range,0,
            -1.0f-2*v->desc[1]/w,1.0f+2*v->desc[2]/h,-clip[4]/range,1};
        memcpy(mvp,screen,sizeof(screen));
        static unsigned count;
        if (!count++) {
            const GuestLitVertex *p=hle_ptr(va);
            float rhw;
            memcpy(&rhw,&p->reserved,sizeof(rhw));
            fprintf(stderr,"[屏幕顶点] caller=%08X 数量=%u 纹理=%d 首点=%g,%g,%g RHW=%g 颜色=%08X\n",
                g_cur_func,nv,ti,p->x,p->y,p->z,rhw,p->diffuse);
        }
    } else {
        /* 只放宽宿主裁剪。Guest 读回矩阵、选取坐标及原版场景判定保持原值。 */
        float projection[16]; memcpy(projection,matrices[2],sizeof(projection));
        static bool far_reported;
        if (fy_desktop_window() && fy_scene_extend_far(projection) && !far_reported) {
            far_reported=true;
            float depth=matrices[2][10]*matrices[2][11];
            fprintf(stderr,"[视距] GPU 远裁剪原值约 %g，使用无限远投影\n",-matrices[2][14]/(depth-1));
        }
        fy_scene_mvp(mvp,matrices[0],matrices[1],projection);
        if (movement_view_pending) {
            const float identity[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
            fy_scene_mvp(movement_view_projection,identity,movement_view,projection);
            movement_view_pending=false;
            movement_view_ready=true;
        }
    }
    /* 三维按目标比例扩展视野。局部屏幕顶点仍使用居中的原版逻辑区域。 */
    SDL_Rect viewport={0,0,color_pair.width,color_pair.height};
    if (fvf==0x1c4) {
        uint32_t w=surface_owner->mode_w,h=surface_owner->mode_h;
        bool overlay=!ti && nv==4 && ni==6 && !v->desc[1] && !v->desc[2] &&
            v->desc[3]==w && v->desc[4]==h && full_screen_overlay(hle_ptr(va),w,h);
        if (!overlay) viewport=fy_view_rect(color_pair.width,color_pair.height,w,h);
    } else {
        float correction=scene_horizontal_scale();
        for (unsigned j=0;j<16;j+=4) mvp[j]*=correction;
    }

    float sx=(float)viewport.w/surface_owner->mode_w,sy=(float)viewport.h/surface_owner->mode_h;
    FYSceneState state={.z_enable=rs[7],.z_write=rs[14],.z_func=rs[23]?rs[23]:4,
        .cull=rs[22]?rs[22]:3,.mag_filter=ts[16]?ts[16]:1,.min_filter=ts[17]?ts[17]:1,
        .address=ts[12]?ts[12]:1,
        .color_key=ti && rs[41] && surfaces[ti].key_valid,
        .specular=rs[29]!=0,.alpha_blend=rs[27]!=0,.inverse_color=rs[20]==4,.keep_source=rs[19]==2,.additive=rs[20]==2,.scale_source=rs[19]==5,.square_source=rs[19]==3,
        .viewport={viewport.x+v->desc[1]*sx,viewport.y+v->desc[2]*sy,v->desc[3]*sx,v->desc[4]*sy,clip[4],clip[5]}};
    /* 直接传入原始顶点，所有活动光源由 GPU 计算。 */
    _Static_assert(LIGHT_COUNT==FY_GPU_LIGHTS,"着色器必须覆盖完整光源表");
    Uint64 draw_begin=color_pair.window?SDL_GetTicksNS():0;
    FYSceneUniform uniforms;
    state.unlit=fvf==0x112 && (flags&0x10u);
    if (fvf==0x112 && !state.unlit) {
        const FYNormalVertex *normal=hle_ptr(va);
        for(uint32_t k=0;k<nv;k++)
            if(!isfinite(normal[k].nx)||!isfinite(normal[k].ny)||!isfinite(normal[k].nz)) RET(E_INVALIDARG,8);
        const struct Material *mat=NULL;
        for(size_t k=0;k<material_capacity;k++)
            if(materials[k].refs && materials[k].configured && materials[k].handle==device3.ls[1]) { mat=&materials[k]; break; }
        if(!mat || !device3.ls[1]) hle_fatal("法线光照缺少有效材质 handle=%u",device3.ls[1]);
        float mf[17]; memcpy(mf,mat->data+1,sizeof(mf));
        uint32_t ambient=device3.ls[2];
        FYLighting lighting={.global_ambient={((ambient>>16)&255)/255.0f,((ambient>>8)&255)/255.0f,(ambient&255)/255.0f}};
        if (rs[29] && mf[16]>0 && (mf[8] || mf[9] || mf[10])) {
            if (!fy_scene_eye(lighting.eye,matrices[1])) hle_fatal("镜面光照无法从观察矩阵恢复眼点");
            memcpy(lighting.specular,mf+8,12);
            lighting.power=mf[16];
            /* 首次实际使用镜面材质时留下数值，便于对应已有崩溃日志。 */
            static bool reported_specular;
            if (!reported_specular) {
                reported_specular=true;
                fprintf(stderr,"[镜面材质] R=%g G=%g B=%g 功率=%g\n",mf[8],mf[9],mf[10],mf[16]);
            }
        }
        memcpy(lighting.diffuse,mf,16); memcpy(lighting.ambient,mf+4,12); memcpy(lighting.emissive,mf+12,12);
        FYSceneLight active[LIGHT_COUNT]; uint32_t count=0;
        for(unsigned k=0;k<LIGHT_COUNT;k++) if(v->lights[k]) {
            const Light *l=&lights[k];
            if(!l->configured) hle_fatal("活动视口包含未配置光源");
            if(!(l->desc[19]&1)) continue;
            active[count]=(FYSceneLight){0};
            active[count].no_specular=(l->desc[19]&2)!=0;
            if((l->desc[1]<1 || l->desc[1]>3) || (l->desc[19]&~3u)) hle_fatal("尚未支持活动光源类型=%u flags=%X",l->desc[1],l->desc[19]);
            memcpy(active[count].color,l->desc+2,12);
            /* D3DLIGHT2 的位置从第 6 个 DWORD 起，衰减在范围和聚光指数后面。 */
            active[count].point=l->desc[1]!=3;
            active[count].spot=l->desc[1]==2;
            if (active[count].point) {
                memcpy(active[count].position,l->desc+6,12);
                memcpy(&active[count].range,l->desc+12,4);
                memcpy(active[count].attenuation,l->desc+14,12);
                static bool reported;
                if (!reported) {
                    reported=true;
                    fprintf(stderr,"[点光源] 范围=%g 衰减=%g/%g/%g\n",active[count].range,
                        active[count].attenuation[0],active[count].attenuation[1],active[count].attenuation[2]);
                }
                if (active[count].spot) {
                    memcpy(&active[count].falloff,l->desc+13,4);
                    memcpy(&active[count].theta,l->desc+17,4);
                    memcpy(&active[count].phi,l->desc+18,4);
                }
            }
            if (!active[count].point || active[count].spot)
                memcpy(active[count].direction,l->desc+9,12);
            ++count;
        }
        if (!fy_scene_uniform(&uniforms,matrices[0],&lighting,active,count))
            hle_fatal("光源参数无效：%s",SDL_GetError());
        state.lighting=&uniforms;
        state.light_count=count;
    }
    trace_scene_inputs(fvf,matrices,hle_ptr(va),nv,&state);
    trace_clip(mvp,hle_ptr(va),hle_ptr(ia),ni);

    bool submitted=fy_scene_draw(color_pair.device,&scene_renderer,color_pair.targets[device3.target],surfaces[zi].depth,
                        ti?surfaces[ti].sprite:NULL,&state,mvp,hle_ptr(va),nv,hle_ptr(ia),ni);
    if(!submitted) hle_fatal("DrawIndexedPrimitive GPU 提交失败：%s",SDL_GetError());
    if (draw_begin) {
        ++scene_draws_in_sample;
        scene_submit_ns+=SDL_GetTicksNS()-draw_begin;
    }
    ++device3.scene_draws;
    /* 仅第一场景的显式逐笔诊断：每次回读都会等待 GPU，禁止在正式渲染中启用。
     * 调用者提前建立独立目录；限制数量避免无意产生无限文件。 */
    const char *draw_dir=scene_flip_count?NULL:getenv("FY_CAPTURE_SCENE_DRAWS");
    if(draw_dir && *draw_dir && scene_flip_count==0 && device3.scene_draws<=64) {
        char draw_path[1024];
        int n=snprintf(draw_path,sizeof(draw_path),"%s/draw-%03u.ppm",draw_dir,device3.scene_draws);
        if(n>0 && (size_t)n<sizeof(draw_path)) {
            flush_scene();
            bool saved=fy_gpu_pair_capture_ppm(&color_pair,device3.target,draw_path);
            fprintf(stderr,"[逐笔回读] draw=%u capture=%s\n",device3.scene_draws,saved?"通过":"失败");
        }
    }
    DRAW_TRACE("[三维 GPU] FVF=%03X 已提交 vertices=%u indices=%u texture=%d depth=%u/%u/%u cull=%u\n",
            fvf,nv,ni,ti,state.z_enable,state.z_write,state.z_func,state.cull);
    RET(0,8);
}
/* 未实现槽分别登记，精确区分同一个原版函数中的多笔虚调用。 */
#define FY_DEVICE_UNKNOWN(n) static void device_unknown_##n(void) { \
    device_check(); hle_fatal("Device3 未实现槽 %u 偏移=%02X caller=%08X",n,n*4,g_cur_func); \
}
FY_DEVICE_UNKNOWN(4)
FY_DEVICE_UNKNOWN(7)
FY_DEVICE_UNKNOWN(11)
FY_DEVICE_UNKNOWN(14)
FY_DEVICE_UNKNOWN(15)
FY_DEVICE_UNKNOWN(16)
FY_DEVICE_UNKNOWN(17)
FY_DEVICE_UNKNOWN(18)
FY_DEVICE_UNKNOWN(19)
FY_DEVICE_UNKNOWN(20)
FY_DEVICE_UNKNOWN(27)
FY_DEVICE_UNKNOWN(28)
FY_DEVICE_UNKNOWN(30)
FY_DEVICE_UNKNOWN(31)
FY_DEVICE_UNKNOWN(32)
FY_DEVICE_UNKNOWN(33)
FY_DEVICE_UNKNOWN(34)
FY_DEVICE_UNKNOWN(35)
FY_DEVICE_UNKNOWN(36)
FY_DEVICE_UNKNOWN(41)
static void d3d_unsupported(void) { lookup(A32(0)); hle_fatal("Direct3D3 方法尚未实现 caller=%08X",g_cur_func); }
static void d3d_create_device(void) {
    DrawObject *o=lookup(A32(0)); const uint8_t *iid=APTR(1); uint32_t *out=APTR(3);
    if(!out) RET(E_POINTER,5);
    *out=0;
    if(o!=surface_owner || !color_pair.device || !iid || memcmp(iid,iid_hal,16) || A32(4) || !A32(2) || device3.refs) RET(E_INVALIDARG,5);
    int target=surface_index(A32(2));
    if(target!=1 || !surfaces[target].depth_attachment) RET(E_INVALIDARG,5);
    uint32_t *v=hle_alloc(4); if(!v) RET(E_OUTOFMEMORY,5);
    *v=device_table; memset(&device3,0,sizeof(device3)); device3.view=v; device3.refs=1; device3.target=target; ++surfaces[target].refs;
    *out=hle_va(v); fprintf(stderr,"[D3D3] Device3 逻辑对象=%08X 绑定实际颜色与深度目标\n",*out); RET(0,5);
}
/* 每个未知槽保留单独的分派编号；日志指出具体的 COM 方法序号。 */
#define FY_UNKNOWN_SLOT(n) static void unsupported_##n(void) { \
    DrawObject *o=lookup(A32(0)); \
    hle_fatal("DirectDraw%s 未实现槽 %u（偏移 0x%02X），调用方 VA=%08X", \
              A32(0)==hle_va(o->views+1)?"4":"",n,n*4,g_cur_func); \
}
FY_UNKNOWN_SLOT(3) FY_UNKNOWN_SLOT(4) FY_UNKNOWN_SLOT(5) FY_UNKNOWN_SLOT(6)
FY_UNKNOWN_SLOT(7) FY_UNKNOWN_SLOT(8) FY_UNKNOWN_SLOT(9) FY_UNKNOWN_SLOT(10)
FY_UNKNOWN_SLOT(12) FY_UNKNOWN_SLOT(13) FY_UNKNOWN_SLOT(14) FY_UNKNOWN_SLOT(15)
FY_UNKNOWN_SLOT(16) FY_UNKNOWN_SLOT(17) FY_UNKNOWN_SLOT(18) FY_UNKNOWN_SLOT(19)
FY_UNKNOWN_SLOT(21) FY_UNKNOWN_SLOT(22) FY_UNKNOWN_SLOT(23) FY_UNKNOWN_SLOT(24)
FY_UNKNOWN_SLOT(25) FY_UNKNOWN_SLOT(26) FY_UNKNOWN_SLOT(27)
#undef FY_UNKNOWN_SLOT
static void create(void) {
    uint32_t *out=APTR(1);
    if (!out) RET(E_POINTER,3);
    *out=0;
    /* 当前只提供主设备，NULL GUID；拒绝聚合及未登记的设备。 */
    if (A32(0) || A32(2)) RET(E_NOTIMPL,3);
    for (unsigned i=0;i<16;i++) if (!objects[i].refs) {
        uint32_t *views=hle_alloc(12);
        if (!views) RET(E_OUTOFMEMORY,3);
        views[0]=tables[0]; views[1]=tables[1]; views[2]=tables[2];
        objects[i]=(DrawObject){.views=views,.refs=1}; *out=hle_va(views);
        fprintf(stderr,"[图形诊断] DirectDraw 对象=%08X\n",*out);
        RET(0,3);
    }
    RET(E_OUTOFMEMORY,3);
}
static void enumerate(void) {
    uint32_t callback=A32(0), context=A32(1);
    if (!callback || !recomp_lookup(callback)) RET(E_INVALIDARG,2);
    /* 原版回调将描述复制到固定长度字段；描述短于32字节。
     * 字符串放入 Guest 临时区域，回调返回后释放。 */
    static const char description[]="Diagnostic adapter";
    static const char name[]="FongYungProbe";
    uint32_t mark=hle_scratch_mark();
    uint32_t args[]={0,hle_scratch_copy(description,sizeof(description)),hle_scratch_copy(name,sizeof(name)),context};
    uint32_t result=hle_call_guest(callback,4,args);
    hle_scratch_release(mark);
    fprintf(stderr,"[图形诊断] 枚举回调 VA=%08X 返回=%u，非真实设备\n",callback,result);
    /* 只有一个虚拟设备，回调取消和继续都代表枚举完成。 */
    RET(0,2);
}
static const win32hle_shim shims[]={
    {"DirectDrawCreate",create},{"DirectDrawEnumerateA",enumerate},
    {"FY.DD.QueryInterface",query},{"FY.DD.AddRef",addref},{"FY.DD.Release",release},
    {"FY.DD.GetCaps",get_caps},{"FY.DD.GetDisplayMode",get_display_mode},
    {"FY.DD.SetCooperativeLevel",set_cooperative_level},{"FY.DD.EnumDisplayModes",enum_display_modes},
    {"FY.DD.RestoreDisplayMode",restore_display_mode},
    {"FY.DD.SetDisplayMode",set_display_mode},{"FY.DD.CreateSurface",create_surface},
#define FY_SLOT_ENTRY(n) {"FY.DD.Unsupported." #n,unsupported_##n},
    FY_SLOT_ENTRY(3) FY_SLOT_ENTRY(4) FY_SLOT_ENTRY(5) FY_SLOT_ENTRY(6)
    FY_SLOT_ENTRY(7) FY_SLOT_ENTRY(8) FY_SLOT_ENTRY(9) FY_SLOT_ENTRY(10)
    FY_SLOT_ENTRY(12) FY_SLOT_ENTRY(13) FY_SLOT_ENTRY(14) FY_SLOT_ENTRY(15)
    FY_SLOT_ENTRY(16) FY_SLOT_ENTRY(17) FY_SLOT_ENTRY(18) FY_SLOT_ENTRY(19)
    FY_SLOT_ENTRY(21) FY_SLOT_ENTRY(22) FY_SLOT_ENTRY(23) FY_SLOT_ENTRY(24)
    FY_SLOT_ENTRY(25) FY_SLOT_ENTRY(26) FY_SLOT_ENTRY(27)
#undef FY_SLOT_ENTRY
    {"FY.Surface.QueryInterface",surface_query},{"FY.Surface.AddRef",surface_addref},
    {"FY.Surface.Release",surface_release},{"FY.Surface.GetAttachedSurface",surface_attached},
    {"FY.Surface.GetSurfaceDesc",surface_desc},{"FY.Surface.GetCaps",surface_get_caps},
    {"FY.Surface.Unsupported",surface_unsupported},
    {"FY.Texture.QueryInterface",texture_query},{"FY.Texture.AddRef",texture_addref},
    {"FY.Texture.Release",texture_release},{"FY.Texture.Load",texture_load},
    {"FY.Texture.Unsupported",texture_unsupported},
    {"FY.DD.CreateClipper",create_clipper},{"FY.Clip.QueryInterface",clip_query},
    {"FY.Clip.AddRef",clip_addref},{"FY.Clip.Release",clip_release},
    {"FY.Clip.SetHWnd",clip_set_hwnd},{"FY.Clip.GetHWnd",clip_get_hwnd},
    {"FY.Clip.Unsupported",clip_unsupported},{"FY.Surface.SetClipper",surface_set_clipper},
    {"FY.Surface.Blt",surface_blt},{"FY.Surface.BltFast",surface_blt_fast},{"FY.Surface.Flip",surface_flip},{"FY.Surface.Lock",surface_lock},{"FY.Surface.Unlock",surface_unlock},
    {"FY.Surface.GetDC",surface_get_dc},{"FY.Surface.ReleaseDC",surface_release_dc},
    {"FY.Surface.SetColorKey",surface_set_color_key},{"GetPixel",scratch_get_pixel},{"SetPixel",scratch_set_pixel},
    {"FY.Surface.AddAttachedSurface",surface_add_attached},
    {"FY.D3D.EnumDevices",d3d_enum},{"FY.D3D.EnumZBufferFormats",d3d_enum_z},
    {"FY.D3D.CreateLight",d3d_create_light},{"FY.D3D.CreateMaterial",d3d_create_material},{"FY.D3D.CreateViewport",d3d_create_viewport},{"FY.D3D.CreateDevice",d3d_create_device},{"FY.D3D.Unsupported",d3d_unsupported},
    {"FY.Device.QueryInterface",device_query},{"FY.Device.AddRef",device_addref},{"FY.Device.Release",device_release},
    {"FY.Viewport.QueryInterface",viewport_query},{"FY.Viewport.AddRef",viewport_addref},
    {"FY.Viewport.Release",viewport_release},{"FY.Viewport.SetViewport2",viewport_set2},
    {"FY.Light.QueryInterface",light_query},{"FY.Light.AddRef",light_addref},{"FY.Light.Release",light_release},
    {"FY.Light.SetLight",light_set},{"FY.Light.GetLight",light_get},{"FY.Light.Unsupported",light_unsupported},
    {"FY.Viewport.AddLight",viewport_add_light},{"FY.Viewport.DeleteLight",viewport_delete_light},
    {"FY.Viewport.GetViewport2",viewport_get2},{"FY.Viewport.Clear2",viewport_clear2},{"FY.Viewport.Unsupported",viewport_unsupported},
    {"FY.Material.QueryInterface",material_query},{"FY.Material.AddRef",material_addref},
    {"FY.Material.Release",material_release},{"FY.Material.SetMaterial",material_set},
    {"FY.Material.GetMaterial",material_get},{"FY.Material.GetHandle",material_handle},
    {"FY.Device.GetRenderState",device_get_rs},{"FY.Device.SetRenderState",device_set_rs},
    {"FY.Device.GetLightState",device_get_ls},{"FY.Device.SetLightState",device_set_ls},
    {"FY.Device.GetTexture",device_get_texture},{"FY.Device.SetTexture",device_set_texture},
    {"FY.Device.GetTextureStageState",device_get_ts},{"FY.Device.SetTextureStageState",device_set_ts},
    {"FY.Device.SetTransform",device_set_transform},{"FY.Device.GetTransform",device_get_transform},{"FY.Device.GetCaps",device_get_caps},{"FY.Device.AddViewport",device_add_viewport},{"FY.Device.DeleteViewport",device_delete_viewport},
    {"FY.Device.SetCurrentViewport",device_set_viewport},{"FY.Device.GetCurrentViewport",device_get_viewport},
    {"FY.Device.EnumTextureFormats",device_enum_textures},
    {"FY.Device.Unsupported.4",device_unknown_4},
    {"FY.Device.Unsupported.7",device_unknown_7},
    {"FY.Device.BeginScene",device_begin_scene},
    {"FY.Device.EndScene",device_end_scene},
    {"FY.Device.Unsupported.11",device_unknown_11},
    {"FY.Device.Unsupported.14",device_unknown_14},
    {"FY.Device.Unsupported.15",device_unknown_15},
    {"FY.Device.Unsupported.16",device_unknown_16},
    {"FY.Device.Unsupported.17",device_unknown_17},
    {"FY.Device.Unsupported.18",device_unknown_18},
    {"FY.Device.Unsupported.19",device_unknown_19},
    {"FY.Device.Unsupported.20",device_unknown_20},
    {"FY.Device.Unsupported.27",device_unknown_27},
    {"FY.Device.Unsupported.28",device_unknown_28},
    {"FY.Device.DrawIndexedPrimitive",device_draw_indexed},
    {"FY.Device.Unsupported.30",device_unknown_30},
    {"FY.Device.Unsupported.31",device_unknown_31},
    {"FY.Device.Unsupported.32",device_unknown_32},
    {"FY.Device.Unsupported.33",device_unknown_33},
    {"FY.Device.Unsupported.34",device_unknown_34},
    {"FY.Device.Unsupported.35",device_unknown_35},
    {"FY.Device.Unsupported.36",device_unknown_36},
    {"FY.Device.Unsupported.41",device_unknown_41},
    {NULL,NULL}
};
void fy_ddraw_probe_init(void) {
    win32hle_register(shims);
    /* IDirectDrawSurface4 有45个槽；不支持的槽全部显式失败。 */
    uint32_t *sv=hle_alloc(45*4);
    if (!sv) hle_fatal("Surface 虚表分配失败");
    for (unsigned j=0;j<45;j++) sv[j]=hle_resolve("FY.Surface.Unsupported");
    sv[0]=hle_resolve("FY.Surface.QueryInterface"); sv[1]=hle_resolve("FY.Surface.AddRef");
    sv[2]=hle_resolve("FY.Surface.Release"); sv[12]=hle_resolve("FY.Surface.GetAttachedSurface");
    sv[14]=hle_resolve("FY.Surface.GetCaps"); sv[22]=hle_resolve("FY.Surface.GetSurfaceDesc");
    sv[5]=hle_resolve("FY.Surface.Blt"); sv[7]=hle_resolve("FY.Surface.BltFast"); sv[28]=hle_resolve("FY.Surface.SetClipper");
    sv[17]=hle_resolve("FY.Surface.GetDC"); sv[25]=hle_resolve("FY.Surface.Lock"); sv[26]=hle_resolve("FY.Surface.ReleaseDC");
    sv[29]=hle_resolve("FY.Surface.SetColorKey"); sv[32]=hle_resolve("FY.Surface.Unlock");
    sv[3]=hle_resolve("FY.Surface.AddAttachedSurface"); sv[11]=hle_resolve("FY.Surface.Flip");
    surface_table=hle_va(sv);
    /* IDirect3DTexture2 顺序：IUnknown 三项、GetHandle、PaletteChanged、Load。 */
    uint32_t *tv=hle_alloc(6*4);
    if (!tv) hle_fatal("Texture2 虚表分配失败");
    for (unsigned j=0;j<6;j++) tv[j]=hle_resolve("FY.Texture.Unsupported");
    tv[0]=hle_resolve("FY.Texture.QueryInterface"); tv[1]=hle_resolve("FY.Texture.AddRef");
    tv[2]=hle_resolve("FY.Texture.Release"); tv[5]=hle_resolve("FY.Texture.Load");
    texture_table=hle_va(tv);
    /* Direct3D3 和 Device3 的32位虚表：只接管明确验证的槽。 */
    uint32_t *d3=hle_alloc(12*4), *dv=hle_alloc(42*4);
    if (!d3 || !dv) hle_fatal("D3D3 虚表分配失败");
    for(unsigned j=0;j<12;j++) d3[j]=hle_resolve("FY.D3D.Unsupported");
    d3[0]=hle_resolve("FY.DD.QueryInterface"); d3[1]=hle_resolve("FY.DD.AddRef"); d3[2]=hle_resolve("FY.DD.Release");
    d3[3]=hle_resolve("FY.D3D.EnumDevices"); d3[4]=hle_resolve("FY.D3D.CreateLight"); d3[5]=hle_resolve("FY.D3D.CreateMaterial"); d3[6]=hle_resolve("FY.D3D.CreateViewport"); d3[8]=hle_resolve("FY.D3D.CreateDevice"); d3[10]=hle_resolve("FY.D3D.EnumZBufferFormats");
    tables[2]=hle_va(d3);
    /* 每个未知槽采用独立分派入口；已实现槽在下方填写。 */
    dv[4]=hle_resolve("FY.Device.Unsupported.4");
    dv[7]=hle_resolve("FY.Device.Unsupported.7");
    dv[9]=hle_resolve("FY.Device.BeginScene");
    dv[10]=hle_resolve("FY.Device.EndScene");
    dv[11]=hle_resolve("FY.Device.Unsupported.11");
    dv[14]=hle_resolve("FY.Device.Unsupported.14");
    dv[15]=hle_resolve("FY.Device.Unsupported.15");
    dv[16]=hle_resolve("FY.Device.Unsupported.16");
    dv[17]=hle_resolve("FY.Device.Unsupported.17");
    dv[18]=hle_resolve("FY.Device.Unsupported.18");
    dv[19]=hle_resolve("FY.Device.Unsupported.19");
    dv[20]=hle_resolve("FY.Device.Unsupported.20");
    dv[27]=hle_resolve("FY.Device.Unsupported.27");
    dv[28]=hle_resolve("FY.Device.Unsupported.28");
    dv[29]=hle_resolve("FY.Device.DrawIndexedPrimitive");
    dv[30]=hle_resolve("FY.Device.Unsupported.30");
    dv[31]=hle_resolve("FY.Device.Unsupported.31");
    dv[32]=hle_resolve("FY.Device.Unsupported.32");
    dv[33]=hle_resolve("FY.Device.Unsupported.33");
    dv[34]=hle_resolve("FY.Device.Unsupported.34");
    dv[35]=hle_resolve("FY.Device.Unsupported.35");
    dv[36]=hle_resolve("FY.Device.Unsupported.36");
    dv[41]=hle_resolve("FY.Device.Unsupported.41");
    dv[0]=hle_resolve("FY.Device.QueryInterface"); dv[1]=hle_resolve("FY.Device.AddRef"); dv[2]=hle_resolve("FY.Device.Release");
    dv[3]=hle_resolve("FY.Device.GetCaps"); dv[5]=hle_resolve("FY.Device.AddViewport"); dv[6]=hle_resolve("FY.Device.DeleteViewport");
    dv[12]=hle_resolve("FY.Device.SetCurrentViewport"); dv[13]=hle_resolve("FY.Device.GetCurrentViewport");
    dv[8]=hle_resolve("FY.Device.EnumTextureFormats");
    dv[21]=hle_resolve("FY.Device.GetRenderState"); dv[22]=hle_resolve("FY.Device.SetRenderState");
    dv[23]=hle_resolve("FY.Device.GetLightState"); dv[24]=hle_resolve("FY.Device.SetLightState");
    dv[25]=hle_resolve("FY.Device.SetTransform"); dv[26]=hle_resolve("FY.Device.GetTransform");
    dv[37]=hle_resolve("FY.Device.GetTexture"); dv[38]=hle_resolve("FY.Device.SetTexture");
    dv[39]=hle_resolve("FY.Device.GetTextureStageState"); dv[40]=hle_resolve("FY.Device.SetTextureStageState"); device_table=hle_va(dv);
    uint32_t *vv=hle_alloc(21*4);
    if (!vv) hle_fatal("Viewport3 虚表分配失败");
    for (unsigned j=0;j<21;j++) vv[j]=hle_resolve("FY.Viewport.Unsupported");
    vv[0]=hle_resolve("FY.Viewport.QueryInterface"); vv[1]=hle_resolve("FY.Viewport.AddRef"); vv[2]=hle_resolve("FY.Viewport.Release");
    vv[13]=hle_resolve("FY.Viewport.AddLight"); vv[14]=hle_resolve("FY.Viewport.DeleteLight");
    vv[16]=hle_resolve("FY.Viewport.GetViewport2"); vv[17]=hle_resolve("FY.Viewport.SetViewport2"); vv[20]=hle_resolve("FY.Viewport.Clear2"); viewport_table=hle_va(vv);
    uint32_t *mv=hle_alloc(6*4);
    if (!mv) hle_fatal("Material3 虚表分配失败");
    mv[0]=hle_resolve("FY.Material.QueryInterface"); mv[1]=hle_resolve("FY.Material.AddRef"); mv[2]=hle_resolve("FY.Material.Release");
    mv[3]=hle_resolve("FY.Material.SetMaterial"); mv[4]=hle_resolve("FY.Material.GetMaterial"); mv[5]=hle_resolve("FY.Material.GetHandle");
    material_table=hle_va(mv);
    uint32_t *lv=hle_alloc(6*4);
    if (!lv) hle_fatal("Light 虚表分配失败");
    lv[0]=hle_resolve("FY.Light.QueryInterface"); lv[1]=hle_resolve("FY.Light.AddRef"); lv[2]=hle_resolve("FY.Light.Release");
    lv[3]=hle_resolve("FY.Light.Unsupported"); lv[4]=hle_resolve("FY.Light.SetLight"); lv[5]=hle_resolve("FY.Light.GetLight");
    light_table=hle_va(lv);
    uint32_t *cv=hle_alloc(9*4);
    if (!cv) hle_fatal("Clipper 虚表分配失败");
    for (unsigned j=0;j<9;j++) cv[j]=hle_resolve("FY.Clip.Unsupported");
    cv[0]=hle_resolve("FY.Clip.QueryInterface"); cv[1]=hle_resolve("FY.Clip.AddRef");
    cv[2]=hle_resolve("FY.Clip.Release"); cv[4]=hle_resolve("FY.Clip.GetHWnd"); cv[8]=hle_resolve("FY.Clip.SetHWnd");
    clipper_table=hle_va(cv);
    /* 虚表槽按原版 ABI 排列；未支持的方法全部指向明确失败的分派入口。 */
    for (unsigned i=0;i<2;i++) {
        unsigned slots=i?DD4_SLOTS:DD_SLOTS;
        uint32_t *v=hle_alloc(slots*4);
        if (!v) hle_fatal("图形虚表分配失败");
        for (unsigned j=3;j<slots;j++) {
            if (j==11 || j==20) continue;
            char name[40]; snprintf(name,sizeof(name),"FY.DD.Unsupported.%u",j);
            v[j]=hle_resolve(name);
        }
        v[0]=hle_resolve("FY.DD.QueryInterface"); v[1]=hle_resolve("FY.DD.AddRef");
        v[2]=hle_resolve("FY.DD.Release"); v[11]=hle_resolve("FY.DD.GetCaps");
        v[20]=hle_resolve("FY.DD.SetCooperativeLevel"); v[4]=hle_resolve("FY.DD.CreateClipper");
        if (i) {
            v[12]=hle_resolve("FY.DD.GetDisplayMode"); v[6]=hle_resolve("FY.DD.CreateSurface");
            v[19]=hle_resolve("FY.DD.RestoreDisplayMode");
            v[8]=hle_resolve("FY.DD.EnumDisplayModes"); v[21]=hle_resolve("FY.DD.SetDisplayMode");
        }
        tables[i]=hle_va(v);
    }
}
/* 用原版包围盒函数验证可放宽远面，同时保留近面和侧面的剔除。 */
static bool test_scene_far_bounds(void) {
    uint32_t mark=hle_scratch_mark();
    uint32_t object=hle_scratch(0xa4);
    float bounds[10]={0,0,0,0,-0.1f,0.1f,-0.1f,0.1f,-0.1f,0.1f};
    MEM32(object+0xa0)=hle_scratch_copy(bounds,sizeof(bounds));
    float matrix[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,3,1};
    uint32_t m=hle_scratch_copy(matrix,sizeof(matrix));
    uint32_t args[]={object,m};
    bool ok=hle_call_guest(0x004b0080,2,args)==0;
    fy_scene_ignore_far_plane=1;
    ok &= hle_call_guest(0x004b0080,2,args)==2;
    float *transform=hle_ptr(m);
    transform[14]=-3;
    ok &= hle_call_guest(0x004b0080,2,args)==0;
    transform[14]=0.5f;
    transform[12]=3;
    ok &= hle_call_guest(0x004b0080,2,args)==0;
    fy_scene_ignore_far_plane=0;
    hle_scratch_release(mark);
    fprintf(stderr,"[视距] 原版包围盒远面放宽、近面及侧面剔除=%s\n",ok?"通过":"失败");
    return ok;
}

/* 通过真实分派入口调用 COM 方法，验证32位虚表和64位宿主计数的关系。 */
int fy_ddraw_probe_test(void) {
    uint32_t mark=hle_scratch_mark();
    uint32_t out=hle_scratch(4), other=hle_scratch(4), caps=hle_scratch(CAPS_SIZE+4);
    /* 使用实际 PE 中的 IID，而非仅用宿主自带的常量自检。 */
    uint32_t iid=0x004c855cu, unknown=hle_scratch(16);
    uint32_t create_args[]={0,out,0};
    int ok=hle_call_guest(hle_resolve("DirectDrawCreate"),3,create_args)==0 && MEM32(out);
    if (!ok) { hle_scratch_release(mark); return 1; }
    uint32_t obj=MEM32(out), table=MEM32(obj), query_args[]={obj,iid,other};
    ok &= hle_call_guest(MEM32(table),3,query_args)==0 && MEM32(other)!=0;
    if (!ok) { hle_scratch_release(mark); return 1; }
    uint32_t obj4=MEM32(other), table4=MEM32(obj4);
    query_args[1]=unknown;
    ok &= hle_call_guest(MEM32(table),3,query_args)==E_NOINTERFACE && MEM32(other)==0;
    uint32_t cap_args[]={obj4,caps,0};
    MEM32(caps)=CAPS_SIZE; MEM32(caps+CAPS_SIZE)=0x12345678;
    ok &= hle_call_guest(MEM32(table4+44),3,cap_args)==0 && MEM32(caps+4)==1 && MEM32(caps+CAPS_SIZE)==0x12345678;
    MEM32(caps)=4;
    ok &= hle_call_guest(MEM32(table4+44),3,cap_args)==E_INVALIDARG && MEM32(caps)==4;
    ok &= hle_call_guest(MEM32(table+4),1,&obj)==3;
    ok &= hle_call_guest(MEM32(table+8),1,&obj)==2;
    ok &= hle_call_guest(MEM32(table+8),1,&obj)==1;
    ok &= hle_call_guest(MEM32(table4+8),1,&obj4)==0;
    /* 执行真正的原版枚举函数；检查其自行写入的设备记录，而非宿主直接改写。 */
    uint32_t count=hle_scratch(4);
    ok &= hle_call_guest(0x00412e80u,1,&count)==1 && MEM32(count)==1 && MEM32(0x004dd8f0u)==1;
    ok &= MEM32(0x004fb6d4u)==1 && MEM32(0x004fb6d8u)==1;
    for (unsigned i=0;i<16;i++) ok &= objects[i].refs==0;
    hle_scratch_release(mark);
    fprintf(stderr,"[DirectDraw ABI 与真实枚举回调] %s\n",ok?"通过":"失败");
    return !(ok && test_scene_far_bounds());
}

/* 在已创建的诊断 SDL 窗口上测试实际 Guest 分派、输出边界、无效参数及协作状态。 */
int fy_ddraw_window_test(uint32_t hwnd) {
    uint32_t mark=hle_scratch_mark(), out=hle_scratch(4), other=hle_scratch(4), desc=hle_scratch(128);
    uint32_t ca[]={0,out,0};
    int ok=hle_call_guest(hle_resolve("DirectDrawCreate"),3,ca)==0 && MEM32(out);
    if (!ok) { hle_scratch_release(mark); return 1; }
    uint32_t obj=MEM32(out), qa[]={obj,0x004c855cu,other};
    ok=hle_call_guest(MEM32(MEM32(obj)),3,qa)==0 && MEM32(other);
    if (!ok) { hle_call_guest(MEM32(MEM32(obj)+8),1,&obj); hle_scratch_release(mark); return 1; }
    uint32_t obj4=MEM32(other), table=MEM32(obj4), ma[]={obj4,desc};
    MEM32(desc)=124; MEM32(desc+124)=0x12345678;
    int w=0,h=0; uint32_t bits=0,masks[3]={0};
    ok &= fy_display_mode(&w,&h,&bits,masks);
    ok &= hle_call_guest(MEM32(table+48),2,ma)==0 && MEM32(desc+8)==(uint32_t)h && MEM32(desc+12)==(uint32_t)w && MEM32(desc+84)==bits && MEM32(desc+88)==masks[0] && MEM32(desc+124)==0x12345678;
    MEM32(desc)=4;
    ok &= hle_call_guest(MEM32(table+48),2,ma)==E_INVALIDARG && MEM32(desc)==4;
    uint32_t sa[]={obj4,hwnd,0x808};
    ok &= hle_call_guest(MEM32(table+80),3,sa)==0 && lookup(obj4)->hwnd==hwnd;
    sa[1]=0; ok &= hle_call_guest(MEM32(table+80),3,sa)==E_INVALIDARG && lookup(obj4)->hwnd==hwnd;
    /* 真实原版回调把虚拟模式记录到游戏自己的表中。map 进程独立于游戏启动。 */
    MEM32(0x004dd930)=0;
    uint32_t ea[]={obj4,0,0,0,0x004153f0};
    ok &= hle_call_guest(MEM32(table+32),5,ea)==0 && MEM32(0x004dd930)>=1;
    ok &= MEM32(0x004f9ec0)==640 && MEM32(0x004f9ec4)==480 && MEM32(0x004f9ec8)==16;
    sa[1]=hwnd; sa[2]=0x811;
    ok &= hle_call_guest(MEM32(table+80),3,sa)==0;
    uint32_t da[]={obj4,640,480,16,0,0};
    ok &= hle_call_guest(MEM32(table+84),6,da)==0;
    MEM32(desc)=124;
    ok &= hle_call_guest(MEM32(table+48),2,ma)==0 && MEM32(desc+8)==480 && MEM32(desc+12)==640 && MEM32(desc+84)==16 && MEM32(desc+88)==0xf800;
    da[1]=123; ok &= hle_call_guest(MEM32(table+84),6,da)==E_INVALIDARG && lookup(obj4)->mode_w==640;
    MEM32(desc)=4;
    /* 不合法的表面描述须拒绝并清空输出，不进入实际 GPU 创建。 */
    uint32_t surf[]={obj4,desc,out,0}; MEM32(out)=0xabcdef;
    ok &= hle_call_guest(MEM32(table+24),4,surf)==E_INVALIDARG && MEM32(out)==0;
    /* 只在显式 GPU 自检模式中创建真实资源；默认 map 不需要 Vulkan。 */
    if (fy_gpu_boot_enabled) {
        uint32_t *d=hle_ptr(desc); memset(d,0,124); d[0]=124; d[1]=0x21; d[5]=1; d[26]=0x2218;
        uint32_t sc=hle_scratch(16); MEM32(sc)=4;
        ok &= hle_call_guest(MEM32(table+24),4,surf)==0 && MEM32(out)!=0;
        uint32_t front=MEM32(out), vt=MEM32(front), aa[]={front,sc,other};
        ok &= hle_call_guest(MEM32(vt+48),3,aa)==0 && MEM32(other)!=0;
        uint32_t back=MEM32(other), sd[]={back,desc}; MEM32(desc)=124;
        ok &= hle_call_guest(MEM32(vt+88),2,sd)==0 && MEM32(desc+8)==480 && MEM32(desc+12)==640 && MEM32(desc+84)==16 && MEM32(desc+124)==0x12345678;
        /* 真实 Clipper 对象与表面各持引用；调用方释放后表面仍持有。 */
        uint32_t clip_out=hle_scratch(4), clip_args[]={obj4,0,clip_out,0};
        ok &= hle_call_guest(MEM32(table+16),4,clip_args)==0 && MEM32(clip_out)!=0;
        uint32_t clip=MEM32(clip_out), cv=MEM32(clip), ca2[]={clip,0,hwnd};
        ok &= hle_call_guest(MEM32(cv+32),3,ca2)==0;
        uint32_t ch[]={clip,clip_out};
        ok &= hle_call_guest(MEM32(cv+16),2,ch)==0 && MEM32(clip_out)==hwnd;
        uint32_t setclip[]={front,clip};
        ok &= hle_call_guest(MEM32(vt+112),2,setclip)==0 && clip_lookup(clip)->refs==2;
        ok &= hle_call_guest(MEM32(cv+8),1,&clip)==1;
        /* 经 Guest Blt 分派实际填充红/绿，回读验证目标没有混淆。 */
        uint32_t fx=hle_scratch(100); memset(hle_ptr(fx),0,100); MEM32(fx)=100;
        uint32_t bl[]={front,0,0,0,0x400,fx}; MEM32(fx+80)=0xf800;
        ok &= hle_call_guest(MEM32(vt+20),6,bl)==0;
        bl[0]=back; MEM32(fx+80)=0x07e0;
        ok &= hle_call_guest(MEM32(vt+20),6,bl)==0;
        Uint8 a[4]={0}, b[4]={0}; const Uint8 red[4]={255,0,0,255}, green[4]={0,255,0,255};
        ok &= fy_gpu_pair_read_pixel(&color_pair,0,a) && fy_gpu_pair_read_pixel(&color_pair,1,b);
        ok &= !memcmp(a,red,4) && !memcmp(b,green,4);
        fprintf(stderr,"[Guest Blt 回读] RGBA=%u,%u,%u,%u / %u,%u,%u,%u\n",a[0],a[1],a[2],a[3],b[0],b[1],b[2],b[3]);
        /* 通过原版虚表调用 Flip，用实际 GPU 读回确认交换后的颜色和反向交换。
         * 不改变下方测试的红色前表面和绿色后表面初始条件。 */
        uint32_t flip_args[]={front,0,1};
        int flip_ok=hle_call_guest(MEM32(vt+44),3,flip_args)==0;
        flip_ok &= fy_gpu_pair_read_pixel(&color_pair,0,a) && !memcmp(a,green,4);
        flip_ok &= fy_gpu_pair_read_pixel(&color_pair,1,b) && !memcmp(b,red,4);
        flip_args[1]=back; flip_args[2]=8;
        flip_ok &= hle_call_guest(MEM32(vt+44),3,flip_args)==0;
        flip_ok &= fy_gpu_pair_read_pixel(&color_pair,0,a) && !memcmp(a,red,4);
        flip_ok &= fy_gpu_pair_read_pixel(&color_pair,1,b) && !memcmp(b,green,4);
        ok &= flip_ok;
        fprintf(stderr,"[Flip Guest ABI] 双向颜色目标交换及回读 %s\n",flip_ok?"通过":"失败");
        /* 测色表面独立于 GPU：SetPixel 结果必须与 Lock 中的真实16位像素一致。 */
        memset(d,0,124); d[0]=124; d[1]=7; d[2]=d[3]=64; d[26]=0x40;
        ok &= hle_call_guest(MEM32(table+24),4,surf)==0 && MEM32(out)!=0;
        uint32_t scratch=MEM32(out), getdc[]={scratch,other};
        ok &= hle_call_guest(MEM32(vt+68),2,getdc)==0 && MEM32(other)==SCRATCH_DC_BASE;
        uint32_t px[]={SCRATCH_DC_BASE,0,0,0x0000ff00};
        ok &= hle_call_guest(hle_resolve("SetPixel"),4,px)==0xff00;
        ok &= hle_call_guest(hle_resolve("GetPixel"),3,px)==0xff00;
        /* 通过实际 Guest DIB、DC、BitBlt 接口，将底行优先的索引图复制到测色表面。 */
        uint32_t bmi=hle_scratch(40+1024), bitsout=hle_scratch(4);
        memset(hle_ptr(bmi),0,40+1024); MEM32(bmi)=40; MEM32(bmi+4)=3; MEM32(bmi+8)=2;
        MEM16(bmi+12)=1; MEM16(bmi+14)=8; MEM32(bmi+44)=0x00ff0000;
        uint32_t dibargs[]={0,bmi,0,bitsout,0,0},dib=hle_call_guest(hle_resolve("CreateDIBSection"),6,dibargs);
        uint32_t dcarg=SCRATCH_DC_BASE,memdc=hle_call_guest(hle_resolve("CreateCompatibleDC"),1,&dcarg),sel[]={memdc,dib};
        if (!dib || !memdc || !MEM32(bitsout)) hle_fatal("DIB 表面集成自检创建失败");
        MEM8(MEM32(bitsout)+4)=1;
        ok &= hle_call_guest(hle_resolve("SelectObject"),2,sel)!=0;
        uint32_t copy[]={SCRATCH_DC_BASE,1,1,3,2,memdc,0,0,0xcc0020};
        ok &= hle_call_guest(hle_resolve("BitBlt"),9,copy)==1;
        uint32_t sample[]={SCRATCH_DC_BASE,1,1};
        ok &= hle_call_guest(hle_resolve("GetPixel"),3,sample)==0xff;
        sample[2]=2; ok &= hle_call_guest(hle_resolve("GetPixel"),3,sample)==0;
        ok &= hle_call_guest(hle_resolve("DeleteDC"),1,&memdc)==1;
        ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&dib)==1;
        fprintf(stderr,"[DIB 到 RGB565 Guest BitBlt] %s\n",ok?"通过":"失败");
        uint32_t unlockdc[]={scratch,SCRATCH_DC_BASE};
        ok &= hle_call_guest(MEM32(vt+104),2,unlockdc)==0;
        MEM32(desc)=124; uint32_t la[]={scratch,0,desc,0,0};
        ok &= hle_call_guest(MEM32(vt+100),5,la)==0 && MEM32(desc+16)==128 && MEM16(MEM32(desc+36))==0x07e0 && MEM32(desc+124)==0x12345678;
        MEM32(desc)=124; ok &= hle_call_guest(MEM32(vt+100),5,la)==E_INVALIDARG;
        uint32_t ua[]={scratch,0}; ok &= hle_call_guest(MEM32(vt+128),2,ua)==0;
        ok &= hle_call_guest(MEM32(vt+128),2,ua)==E_INVALIDARG;
        /* 通过 Guest BltFast 真正绘制两个三角形；回读验证色键不覆盖红色背景。 */
        uint32_t key=hle_scratch(8); MEM32(key)=MEM32(key+4)=0;
        uint32_t key_args[]={scratch,8,key}; ok &= hle_call_guest(MEM32(vt+116),3,key_args)==0;
        uint32_t br=hle_scratch(16); MEM32(br)=MEM32(br+4)=0; MEM32(br+8)=3; MEM32(br+12)=2;
        uint32_t fast[]={front,10,20,scratch,br,0x11};
        ok &= hle_call_guest(MEM32(vt+28),6,fast)==0;
        Uint8 p0[4]={0},p1[4]={0},p2[4]={0};
        ok &= fy_gpu_texture_read(color_pair.device,color_pair.targets[0],10,20,p0) && !memcmp(p0,green,4);
        ok &= fy_gpu_texture_read(color_pair.device,color_pair.targets[0],11,20,p1) && !memcmp(p1,red,4);
        ok &= fy_gpu_texture_read(color_pair.device,color_pair.targets[0],9,20,p2) && !memcmp(p2,red,4);
        fast[1]=30; ok &= hle_call_guest(MEM32(vt+28),6,fast)==0 && !surfaces[2].sprite_dirty;
        fprintf(stderr,"[BltFast GPU 色键回读及缓存] %s\n",ok?"通过":"失败");
        /* 宝箱路径使用 Blt 和源色键。两列放大为四列，透明列保留背景红色。 */
        uint32_t dest_rect=hle_scratch(16);
        MEM32(dest_rect)=40; MEM32(dest_rect+4)=24;
        MEM32(dest_rect+8)=44; MEM32(dest_rect+12)=28;
        MEM32(br+8)=2;
        uint32_t keyed_blt[]={front,dest_rect,scratch,br,0x01008000,0};
        bool keyed_ok=hle_call_guest(MEM32(vt+20),6,keyed_blt)==0
            && fy_gpu_texture_read(color_pair.device,color_pair.targets[0],41,25,p0) && !memcmp(p0,green,4)
            && fy_gpu_texture_read(color_pair.device,color_pair.targets[0],42,25,p1) && !memcmp(p1,red,4);
        MEM32(dest_rect+8)=0;
        keyed_ok &= hle_call_guest(MEM32(vt+20),6,keyed_blt)==DDERR_INVALIDRECT
            && fy_gpu_texture_read(color_pair.device,color_pair.targets[0],41,25,p0) && !memcmp(p0,green,4);
        MEM32(br+8)=3;
        ok &= keyed_ok;
        fprintf(stderr,"[Blt 源色键及缩放] %s\n",keyed_ok?"通过":"失败");
        /* 无效矩形返回原版 HRESULT；原来的缓存和目标像素必须完全不变。 */
        MEM32(br+8)=MEM32(br+12)=0;
        int rect_ok=hle_call_guest(MEM32(vt+28),6,fast)==DDERR_INVALIDRECT;
        MEM32(br+8)=65; MEM32(br+12)=2;
        rect_ok &= hle_call_guest(MEM32(vt+28),6,fast)==DDERR_INVALIDRECT;
        MEM32(br+8)=3; fast[1]=color_pair.width;
        rect_ok &= hle_call_guest(MEM32(vt+28),6,fast)==DDERR_INVALIDRECT;
        rect_ok &= fy_gpu_texture_read(color_pair.device,color_pair.targets[0],30,20,p0) && !memcmp(p0,green,4) && !surfaces[2].sprite_dirty;
        ok &= rect_ok;
        fprintf(stderr,"[BltFast Guest ABI] 空矩形及越界错误返回 %s\n",rect_ok?"通过":"失败");

        /* 第二个离屏表面必须与测色表面独立；使用实际 400×20 请求及奇数宽度回归。 */
        memset(d,0,124); d[0]=124; d[1]=7; d[2]=20; d[3]=400; d[26]=0x40;
        ok &= hle_call_guest(MEM32(table+24),4,surf)==0 && MEM32(out)!=0;
        uint32_t text=MEM32(out), text_dc[]={text,other};
        ok &= hle_call_guest(MEM32(vt+68),2,text_dc)==0 && MEM32(other)==SCRATCH_DC_BASE+1;
        uint32_t tp[]={SCRATCH_DC_BASE+1,399,19,0x000000ff};
        ok &= hle_call_guest(hle_resolve("SetPixel"),4,tp)==0xff;
        tp[1]=400; ok &= hle_call_guest(hle_resolve("SetPixel"),4,tp)==UINT32_MAX;
        uint32_t wrong_dc[]={scratch,SCRATCH_DC_BASE+1};
        ok &= hle_call_guest(MEM32(vt+104),2,wrong_dc)==E_INVALIDARG;
        text_dc[1]=SCRATCH_DC_BASE+1; ok &= hle_call_guest(MEM32(vt+104),2,text_dc)==0;
        MEM32(desc)=124; la[0]=text;
        ok &= hle_call_guest(MEM32(vt+100),5,la)==0 && MEM32(desc+16)==800 && MEM16(MEM32(desc+36)+19*800+399*2)==0xf800;
        ua[0]=text; ok &= hle_call_guest(MEM32(vt+128),2,ua)==0;
        MEM32(desc)=124; la[0]=scratch;
        ok &= hle_call_guest(MEM32(vt+100),5,la)==0 && MEM16(MEM32(desc+36))==0x07e0;
        ua[0]=scratch; ok &= hle_call_guest(MEM32(vt+128),2,ua)==0;
        ok &= hle_call_guest(MEM32(vt+8),1,&text)==0 && !surfaces[3].pixels;
        memset(d,0,124); d[0]=124; d[1]=7; d[2]=2; d[3]=3; d[26]=0x40;
        ok &= hle_call_guest(MEM32(table+24),4,surf)==0 && MEM32(out)!=0;
        uint32_t odd=MEM32(out); MEM32(desc)=124; la[0]=odd;
        /* 奇数宽度、矩形填充和未覆盖像素必须保持正确，避免写入行尾填充。 */
        uint32_t rect=hle_scratch(16); MEM32(rect)=1; MEM32(rect+4)=0; MEM32(rect+8)=3; MEM32(rect+12)=1;
        bl[0]=odd; bl[1]=rect; MEM32(fx+80)=0xf800;
        ok &= hle_call_guest(MEM32(vt+20),6,bl)==0; bl[1]=0;
        ok &= hle_call_guest(MEM32(vt+100),5,la)==0 && MEM32(desc+16)==8;
        uint32_t oddbits=MEM32(desc+36);
        ok &= MEM16(oddbits)==0 && MEM16(oddbits+2)==0xf800 && MEM16(oddbits+4)==0xf800 && MEM16(oddbits+6)==0 && MEM16(oddbits+10)==0;
        ua[0]=odd; ok &= hle_call_guest(MEM32(vt+128),2,ua)==0;
        ok &= hle_call_guest(MEM32(vt+8),1,&odd)==0;
        ok &= hle_call_guest(MEM32(vt+8),1,&scratch)==0 && !surfaces[2].pixels;
        fprintf(stderr,"[多离屏表面尺寸、隔离和行对齐] %s\n",ok?"通过":"失败");
        fprintf(stderr,"[Clipper、GPU 填充与离屏测色 ABI] %s\n",ok?"通过":"失败");
        /* 使用实际原版枚举回调检验描述布局；游戏表中的数据由游戏代码生成。 */
        uint32_t d3iid=hle_scratch_copy(iid_d3d3,16), devid=hle_scratch_copy(iid_device3,16);
        uint32_t q3[]={obj4,d3iid,other};
        if(hle_call_guest(MEM32(table),3,q3)!=0 || !MEM32(other)) hle_fatal("D3D3 自检查询失败");
        uint32_t d3=MEM32(other), d3vt=MEM32(d3);
        MEM32(0x004dd938)=0;
        uint32_t enum3[]={d3,0x00415430,0};
        ok &= hle_call_guest(MEM32(d3vt+12),3,enum3)==0 && MEM32(0x004dd938)==1;
        ok &= !memcmp(hle_ptr(0x004fa2e4),iid_hal,16) && MEM32(0x004fa2f4)==1 && MEM32(0x004fa2fc)==1;
        uint32_t guid=hle_scratch_copy(iid_hal,16), fmt=hle_scratch(32);
        memset(hle_ptr(fmt),0,32); MEM32(fmt+4)=0x400; MEM32(0x004dd93c)=0;
        uint32_t ez[]={d3,guid,0x004154f0,fmt};
        ok &= hle_call_guest(MEM32(d3vt+40),4,ez)==0 && MEM32(0x004dd93c)==1 && MEM32(fmt+12)==16;
        /* 先拒绝错误尺寸，再按游戏实际请求建立 D16 纹理。 */
        memset(d,0,124); d[0]=124; d[1]=0x1007; d[2]=480; d[3]=639; d[26]=0x24000;
        memcpy(d+18,hle_ptr(fmt),32);
        ok &= hle_call_guest(MEM32(table+24),4,surf)==E_INVALIDARG && !MEM32(out);
        d[3]=640;
        if(hle_call_guest(MEM32(table+24),4,surf)!=0 || !MEM32(out)) hle_fatal("D16 自检创建失败");
        uint32_t z=MEM32(out), zdesc[]={z,desc}; MEM32(desc)=124;
        ok &= hle_call_guest(MEM32(vt+88),2,zdesc)==0 && MEM32(desc+76)==0x400 && MEM32(desc+84)==16 && MEM32(desc+124)==0x12345678;
        uint32_t zdc[]={z,other}; ok &= hle_call_guest(MEM32(vt+68),2,zdc)==E_NOTIMPL && !MEM32(other);
        uint32_t az[]={back,z}; ok &= hle_call_guest(MEM32(vt+12),2,az)==0;
        ok &= hle_call_guest(MEM32(vt+12),2,az)==E_INVALIDARG;
        MEM32(sc)=0x20000; uint32_t gz[]={back,sc,other};
        ok &= hle_call_guest(MEM32(vt+48),3,gz)==0 && MEM32(other)==z;
        ok &= hle_call_guest(MEM32(vt+8),1,&z)==2;
        ok &= hle_call_guest(MEM32(vt+8),1,&z)==1;
        /* Device3 保持后缓冲及其深度对象存活，即使原调用方已释放引用。 */
        uint32_t cd[]={d3,guid,back,out,0};
        if(hle_call_guest(MEM32(d3vt+32),5,cd)!=0 || !MEM32(out)) hle_fatal("Device3 自检创建失败");
        uint32_t dev=MEM32(out), devvt=MEM32(dev), dq[]={dev,devid,other};
        ok &= hle_call_guest(MEM32(devvt),3,dq)==0 && MEM32(other)==dev;
        /* 直接走 Guest 虚表验证场景边界，不凭空提交 GPU 绘制。 */
        int scene_ok=hle_call_guest(MEM32(devvt+40),1,&dev)==D3DERR_SCENE_NOT_IN_SCENE && !device3.scene_active;
        scene_ok &= hle_call_guest(MEM32(devvt+36),1,&dev)==0 && device3.scene_active;
        scene_ok &= hle_call_guest(MEM32(devvt+36),1,&dev)==D3DERR_SCENE_IN_SCENE && device3.scene_active;
        scene_ok &= hle_call_guest(MEM32(devvt+40),1,&dev)==0 && !device3.scene_active;
        scene_ok &= hle_call_guest(MEM32(devvt+36),1,&dev)==0;
        scene_ok &= hle_call_guest(MEM32(devvt+40),1,&dev)==0 && !device3.scene_active;
        /* 使用独立构造的三角形验证布局、索引越界及非有限坐标。
         * 有效绘制仍不提交；当前的测试目标是 ABI，避免假阳性。 */
        GuestLitVertex tri[3]={{.x=0,.y=0,.z=1},{.x=1,.y=0,.z=1},{.x=0,.y=1,.z=1}};
        uint16_t ix[3]={0,1,2};
        uint32_t maxidx=0;
        /* 开场人物起身后的首笔屏幕矩形使用四个已变换顶点和六个索引。 */
        GuestLitVertex overlay[4]={{.diffuse=0x80000000},
            {.y=480,.diffuse=0x80000000},{.x=640,.y=480,.diffuse=0x80000000},
            {.x=640,.diffuse=0x80000000}};
        bool overlay_ok=full_screen_overlay(overlay,640,480);
        overlay[0].y=overlay[3].y=416;
        overlay_ok &= !full_screen_overlay(overlay,640,480);
        fprintf(stderr,"[遮罩] 整屏渐变与局部对白识别%s\n",overlay_ok?"通过":"失败");
        ok &= overlay_ok;
        bool draw_ok=draw_shape_valid(4,0x1c4,0x1000,4,0x2000,6)
            && draw_shape_valid(4,0x1e2,0x1000,3,0x2000,3)
            && !draw_shape_valid(4,0x1e2,0xfffffffcu,3,0x2000,3)
            && !draw_shape_valid(4,0x1e2,0x1000,3,0x2000,2)
            && draw_data_valid(tri,3,ix,3,&maxidx) && maxidx==2;
        ix[2]=3; draw_ok &= !draw_data_valid(tri,3,ix,3,&maxidx);
        ix[2]=2; tri[1].x=NAN; draw_ok &= !draw_data_valid(tri,3,ix,3,&maxidx);
        uint32_t no_scene_draw[]={dev,4,0x1e2,0,3,0,3,0};
        draw_ok &= hle_call_guest(MEM32(devvt+116),8,no_scene_draw)==D3DERR_SCENE_NOT_IN_SCENE;
        fprintf(stderr,"[DrawIndexedPrimitive 输入 ABI] 地址算术、三角形、索引、有限值及场景边界：%s\n",draw_ok?"通过":"失败");
        ok &= draw_ok;
        ok &= scene_ok;
        fprintf(stderr,"[Scene Guest ABI] 配对、重复开始、未开始结束、再次使用：%s\n",scene_ok?"通过":"失败");

        /* 原版纹理格式回调写入自己的 DDSURFACEDESC2，验证32位 ABI 和选择语义。 */
        uint32_t tc=hle_scratch(128); memset(hle_ptr(tc),0,128); MEM32(tc+4)=16; MEM32(tc+124)=0x12345678;
        uint32_t et[]={dev,0x00415550,tc}; uint32_t saved=MEM32(0x004f9e84); MEM32(0x004f9e84)=1;
        ok &= hle_call_guest(MEM32(devvt+32),3,et)==0 && MEM32(tc+72)==32 && MEM32(tc+84)==16 &&
            MEM32(tc+88)==0xf800 && MEM32(tc+92)==0x07e0 && MEM32(tc+96)==0x001f && MEM32(tc+124)==0x12345678;
        MEM32(0x004f9e84)=saved;
        /* 真实纹理上传测试：两行奇数宽度、行末填充，确认颜色与透明度而非只检查对象存在。 */
        uint16_t texels[8]={0xf800,0x07e0,0x001f,0xdead,0xffff,0,0xf81f,0xbeef};
        const Uint8 expected[6][4]={{255,0,0,255},{0,255,0,255},{0,0,255,255},{255,255,255,255},{0,0,0,255},{255,0,255,255}};
        SDL_GPUTexture *tex=fy_gpu_texture_create(color_pair.device,3,2);
        int texok=tex!=NULL;
        if (tex) {
            texok &= !fy_gpu_texture_upload(&color_pair,tex,3,2,SDL_PIXELFORMAT_RGB565,texels,5);
            texok &= fy_gpu_texture_upload(&color_pair,tex,3,2,SDL_PIXELFORMAT_RGB565,texels,8);
            for (unsigned k=0;k<6;k++) {
                Uint8 pixel[4]={0};
                texok &= fy_gpu_texture_read(color_pair.device,tex,k%3,k/3,pixel) && !memcmp(pixel,expected[k],4);
            }
            SDL_ReleaseGPUTexture(color_pair.device,tex);
        }
        ok &= texok;
        fprintf(stderr,"[RGB565 纹理上传及六像素回读] %s\n",texok?"通过":"失败");
        /* 通过真实 Guest 虚表建立两张纹理。源端锁定后写入已知像素，
         * 目标端 Load 必须执行 GPU 上传，且释放不同接口时保持共同身份。 */
        fill_mode(d,3,2,16,rgb565); d[1]=0x1007; d[26]=0x1800;
        int toktest=1;
        if(hle_call_guest(MEM32(table+24),4,surf)!=0 || !MEM32(out)) hle_fatal("Texture2 源创建失败");
        uint32_t tsrc=MEM32(out);
        d[26]=0x04005000;
        if(hle_call_guest(MEM32(table+24),4,surf)!=0 || !MEM32(out)) hle_fatal("Texture2 目标创建失败");
        uint32_t tdst=MEM32(out);
        int deferred_index=surface_index(tdst);
        bool deferred_ok=!surfaces[deferred_index].pixels && !surfaces[deferred_index].sprite;
        uint32_t prelock[]={tdst,0,desc,1,0}; MEM32(desc)=124;
        deferred_ok &= hle_call_guest(MEM32(vt+100),5,prelock)==E_NOTIMPL;
        uint32_t locktex[]={tsrc,0,desc,1,0}; MEM32(desc)=124;
        if(hle_call_guest(MEM32(vt+100),5,locktex)!=0) hle_fatal("Texture2 源锁定失败");
        memcpy(hle_ptr(MEM32(desc+36)),texels,sizeof(texels));
        uint32_t unlocktex[]={tsrc,0};
        toktest &= hle_call_guest(MEM32(vt+128),2,unlocktex)==0;
        uint32_t ti=hle_scratch_copy(iid_texture2,16), tq[]={tsrc,ti,other};
        if(hle_call_guest(MEM32(vt),3,tq)!=0 || !MEM32(other)) hle_fatal("Texture2 查询失败");
        uint32_t ti_src=MEM32(other), tvt=MEM32(ti_src);
        tq[0]=tdst;
        if(hle_call_guest(MEM32(vt),3,tq)!=0 || !MEM32(other)) hle_fatal("Texture2 目标查询失败");
        uint32_t ti_dst=MEM32(other), tl[]={ti_dst,ti_src};
        uint32_t unready[]={dev,0,ti_dst}, selfload[]={ti_dst,ti_dst};
        deferred_ok &= hle_call_guest(MEM32(devvt+152),3,unready)==E_INVALIDARG;
        deferred_ok &= hle_call_guest(MEM32(tvt+20),2,selfload)==E_INVALIDARG && !surfaces[deferred_index].pixels;
        toktest &= hle_call_guest(MEM32(tvt+20),2,tl)==0;
        SurfaceView *tobj=&surfaces[surface_index(tdst)];
        deferred_ok &= tobj->pixels && tobj->sprite && !memcmp(tobj->pixels,texels,sizeof(texels));
        fprintf(stderr,"[Texture2 延迟分配 ABI] Load 前无存储、未加载拒绝、真实分配：%s\n",deferred_ok?"通过":"失败");
        toktest &= deferred_ok;
        for (unsigned k=0;k<6;k++) {
            Uint8 pixel[4]={0};
            toktest &= tobj->sprite && fy_gpu_texture_read(color_pair.device,tobj->sprite,k%3,k/3,pixel)
                && !memcmp(pixel,expected[k],4);
        }
        /* 从尚未上传的源纹理测试首次绑定、重复绑定、查询和释放。
         * GetTexture 按 COM 约定返回新的引用，解除绑定归还设备持有的引用。 */
        uint32_t bt[]={dev,0,ti_src}, gt0[]={dev,0,other};
        int bs=texture_index(ti_src);
        bool bind_ok=hle_call_guest(MEM32(devvt+152),3,bt)==0;
        SDL_GPUTexture *cached=surfaces[bs].sprite;
        bind_ok &= cached!=NULL && surfaces[bs].refs==3;
        bind_ok &= hle_call_guest(MEM32(devvt+152),3,bt)==0 &&
            surfaces[bs].sprite==cached && surfaces[bs].refs==3;
        for (unsigned k=0;k<6;k++) {
            Uint8 sample[4]={0};
            bind_ok &= cached && fy_gpu_texture_read(color_pair.device,cached,k%3,k/3,sample) &&
                !memcmp(sample,expected[k],4);
        }
        bind_ok &= hle_call_guest(MEM32(devvt+148),3,gt0)==0 && MEM32(other)==ti_src;
        bind_ok &= hle_call_guest(MEM32(tvt+8),1,&ti_src)==3;
        bt[1]=8; bind_ok &= hle_call_guest(MEM32(devvt+152),3,bt)==E_INVALIDARG;
        bt[1]=0; bt[2]=0;
        bind_ok &= hle_call_guest(MEM32(devvt+152),3,bt)==0 && surfaces[bs].refs==2;
        bind_ok &= hle_call_guest(MEM32(devvt+148),3,gt0)==0 && !MEM32(other);
        fprintf(stderr,"[Device3 纹理绑定 ABI] 首次上传、六像素、缓存、引用与解绑：%s\n",bind_ok?"通过":"失败");
        toktest &= bind_ok;
        /* 检查源色键覆盖目标、无源色键保留目标、GPU 透明度以及描述回读。
         * 不改变原版资产；使用上面构造的六个测试像素。 */
        uint32_t keybuf=hle_scratch(8), keyargs[]={tdst,8,keybuf};
        MEM32(keybuf)=MEM32(keybuf+4)=0x001f;
        bool key_ok=hle_call_guest(MEM32(vt+116),3,keyargs)==0;
        key_ok &= hle_call_guest(MEM32(tvt+20),2,tl)==0 && tobj->key_valid && tobj->key_low==0x001f;
        Uint8 transparent[4]={0}, opaque[4]={0};
        key_ok &= fy_gpu_texture_read(color_pair.device,tobj->sprite,2,0,transparent) && transparent[3]==0;
        key_ok &= fy_gpu_texture_read(color_pair.device,tobj->sprite,0,0,opaque) && opaque[3]==255;
        keyargs[0]=tsrc; MEM32(keybuf)=MEM32(keybuf+4)=0xf800;
        key_ok &= hle_call_guest(MEM32(vt+116),3,keyargs)==0;
        key_ok &= hle_call_guest(MEM32(tvt+20),2,tl)==0 && tobj->key_low==0xf800;
        key_ok &= fy_gpu_texture_read(color_pair.device,tobj->sprite,0,0,transparent) && transparent[3]==0;
        MEM32(desc)=124; uint32_t keydesc[]={tdst,desc};
        key_ok &= hle_call_guest(MEM32(vt+88),2,keydesc)==0 && (MEM32(desc+4)&0x10000) &&
                  MEM32(desc+64)==0xf800 && MEM32(desc+68)==0xf800;
        /* 独立验证 CreateSurface 从描述读取色键，包括未分配像素的目标。 */
        fill_mode(d,3,2,16,rgb565); d[1]=0x11007; d[26]=0x04005000;
        d[16]=d[17]=0x07e0;
        if(hle_call_guest(MEM32(table+24),4,surf)!=0 || !MEM32(out)) hle_fatal("色键延迟纹理自检创建失败");
        uint32_t kt=MEM32(out);
        SurfaceView *ks=&surfaces[surface_index(kt)];
        key_ok &= ks->key_valid && ks->key_low==0x07e0 && !ks->pixels && !ks->sprite;
        key_ok &= hle_call_guest(MEM32(vt+8),1,&kt)==0;
        fprintf(stderr,"[Texture2 色键 Guest ABI] 创建、继承、覆盖、透明回读与描述：%s\n",key_ok?"通过":"失败");
        toktest &= key_ok;
        tq[0]=ti_dst; tq[1]=hle_scratch_copy(iid_unknown,16);
        toktest &= hle_call_guest(MEM32(tvt),3,tq)==0 && MEM32(other)==tdst;
        toktest &= hle_call_guest(MEM32(vt+8),1,&tdst)==2;
        toktest &= hle_call_guest(MEM32(vt+8),1,&tsrc)==1;
        toktest &= hle_call_guest(MEM32(tvt+8),1,&ti_src)==0;
        toktest &= hle_call_guest(MEM32(tvt+8),1,&ti_dst)==1;
        toktest &= hle_call_guest(MEM32(vt+8),1,&tdst)==0;
        fprintf(stderr,"[Texture2 Guest ABI] Lock、Load、六像素回读、共同身份及释放：%s\n",toktest?"通过":"失败");
        ok &= toktest;
        /* 视口参数与引用生命周期验证：独立视口、重复绑定拒绝、描述边界及当前视口引用。 */
        uint32_t va[]={d3,out,0};
        if (hle_call_guest(MEM32(d3vt+24),3,va)!=0 || !MEM32(out)) hle_fatal("Viewport3 自检创建失败");
        uint32_t vp=MEM32(out), vv=MEM32(vp), av[]={dev,vp};
        ok &= hle_call_guest(MEM32(devvt+20),2,av)==0;
        ok &= hle_call_guest(MEM32(devvt+20),2,av)==E_INVALIDARG;
        uint32_t vd=hle_scratch(48); uint32_t data[]={44,0,0,640,480,0xbf800000,0x3f800000,0x40000000,0x40000000,0,0x3f800000,0x12345678};
        memcpy(hle_ptr(vd),data,sizeof(data)); uint32_t vs[]={vp,vd};
        MEM32(vd+12)=641; ok &= hle_call_guest(MEM32(vv+68),2,vs)==E_INVALIDARG;
        MEM32(vd+12)=640; ok &= hle_call_guest(MEM32(vv+68),2,vs)==0;
        memset(hle_ptr(vd+4),0,40);
        ok &= hle_call_guest(MEM32(vv+64),2,vs)==0 && !memcmp(hle_ptr(vd),data,sizeof(data));
        ok &= hle_call_guest(MEM32(devvt+48),2,av)==0;
        uint32_t gv[]={dev,other}; ok &= hle_call_guest(MEM32(devvt+52),2,gv)==0 && MEM32(other)==vp;
        /* 整面颜色及深度清除通过实际 GPU Render Pass；随后仅清深度，验证颜色保留。 */
        uint32_t cr=hle_scratch(16); uint32_t clear_rect[]={0,0,640,480};
        memcpy(hle_ptr(cr),clear_rect,sizeof(clear_rect));
        uint32_t ca[]={vp,1,cr,3,0xff123456,0x3f800000,0};
        uint8_t pixel[4], clear_expected[]={0x12,0x34,0x56,0xff};
        bool clear_ok=hle_call_guest(MEM32(vv+80),7,ca)==0 &&
            fy_gpu_pair_read_pixel(&color_pair,1,pixel) && !memcmp(pixel,clear_expected,4);
        ca[3]=2; ca[4]=0xffabcdef; ca[5]=0x3f000000;
        clear_ok &= hle_call_guest(MEM32(vv+80),7,ca)==0 &&
            fy_gpu_pair_read_pixel(&color_pair,1,pixel) && !memcmp(pixel,clear_expected,4);
        ca[5]=0x7fc00000;
        clear_ok &= hle_call_guest(MEM32(vv+80),7,ca)==E_INVALIDARG;
        ca[3]=4; ca[5]=0;
        clear_ok &= hle_call_guest(MEM32(vv+80),7,ca)==E_INVALIDARG;
        fprintf(stderr,"[Clear2 Guest ABI] 颜色回读、独立深度清除、非法参数：%s\n",clear_ok?"通过":"失败");
        ok &= clear_ok;
        /* 方向光描述及独立引用：一个光源可以随视口存活，重复关联必须拒绝。 */
        uint32_t lc[]={d3,out,0};
        if (hle_call_guest(MEM32(d3vt+16),3,lc)!=0 || !MEM32(out)) hle_fatal("Light 自检创建失败");
        uint32_t light=MEM32(out), lvt=MEM32(light), ld=hle_scratch(84);
        uint32_t ldata[21]={80,3,0x3f800000,0x3f800000,0x3f800000,0x3f800000};
        ldata[19]=1; ldata[20]=0x12345678; memcpy(hle_ptr(ld),ldata,sizeof(ldata));
        uint32_t ls[]={light,ld}; ok &= hle_call_guest(MEM32(lvt+16),2,ls)==0;
        memset(hle_ptr(ld+4),0,76);
        ok &= hle_call_guest(MEM32(lvt+20),2,ls)==0 && !memcmp(hle_ptr(ld),ldata,sizeof(ldata));
        uint32_t al[]={vp,light}; ok &= hle_call_guest(MEM32(vv+52),2,al)==0;
        ok &= hle_call_guest(MEM32(vv+52),2,al)==E_INVALIDARG;
        ok &= hle_call_guest(MEM32(lvt+8),1,&light)==1;
        ok &= hle_call_guest(MEM32(vv+56),2,al)==0 && !light_find(light);
        fprintf(stderr,"[Light 描述与视口关联] %s\n",ok?"通过":"失败");
        ok &= hle_call_guest(MEM32(vv+8),1,&vp)==2;
        ok &= hle_call_guest(MEM32(vv+8),1,&vp)==1;
        ok &= hle_call_guest(MEM32(devvt+24),2,av)==0 && !viewport_find(vp) && !device3.current;
        fprintf(stderr,"[Viewport3 描述与生命周期] %s\n",ok?"通过":"失败");
        /* 验证材质80字节结构、编号稳定、不同对象编号隔离以及释放后的对象状态。 */
        uint32_t ma[]={d3,out,0};
        if (hle_call_guest(MEM32(d3vt+20),3,ma)!=0 || !MEM32(out)) hle_fatal("Material3 自检创建失败");
        uint32_t mat=MEM32(out), mvt=MEM32(mat), md=hle_scratch(84);
        uint32_t mdata[21]={80,0x3f800000,0x3f000000,0,0x3f800000}; mdata[20]=0x12345678;
        memcpy(hle_ptr(md),mdata,sizeof(mdata)); uint32_t ms[]={mat,md};
        ok &= hle_call_guest(MEM32(mvt+12),2,ms)==0;
        memset(hle_ptr(md+4),0,76);
        ok &= hle_call_guest(MEM32(mvt+16),2,ms)==0 && !memcmp(hle_ptr(md),mdata,sizeof(mdata));
        uint32_t mh[]={mat,dev,other}; ok &= hle_call_guest(MEM32(mvt+20),3,mh)==0 && MEM32(other)!=0;
        uint32_t handle=MEM32(other); ok &= hle_call_guest(MEM32(mvt+20),3,mh)==0 && MEM32(other)==handle;
        ok &= hle_call_guest(MEM32(d3vt+20),3,ma)==0 && MEM32(out)!=mat;
        uint32_t mat2=MEM32(out); mh[0]=mat2;
        ok &= hle_call_guest(MEM32(mvt+20),3,mh)==0 && MEM32(other)!=handle;
        ok &= hle_call_guest(MEM32(mvt+8),1,&mat2)==0 && hle_call_guest(MEM32(mvt+8),1,&mat)==0;
        /* 同时持有超过原版场景数量的材质，验证扩容后早期对象仍可访问，
         * 句柄不重复，并且全部释放后池可重新建立。 */
        uint32_t many[513], handles[513];
        for (unsigned i=0;i<513;i++) {
            if (hle_call_guest(MEM32(d3vt+20),3,ma)!=0 || !MEM32(out))
                hle_fatal("材质池压力测试创建失败 i=%u",i);
            many[i]=MEM32(out);
            ms[0]=many[i]; memcpy(hle_ptr(md),mdata,sizeof(mdata));
            ok &= hle_call_guest(MEM32(mvt+12),2,ms)==0;
            mh[0]=many[i]; ok &= hle_call_guest(MEM32(mvt+20),3,mh)==0;
            handles[i]=MEM32(other);
            ok &= handles[i]!=0 && (!i || handles[i]>handles[i-1]);
        }
        for (unsigned i=0;i<513;i++) {
            ms[0]=many[i]; MEM32(md)=80; memset(hle_ptr(md+4),0,76);
            ok &= hle_call_guest(MEM32(mvt+16),2,ms)==0 && !memcmp(hle_ptr(md),mdata,80);
            mh[0]=many[i]; ok &= hle_call_guest(MEM32(mvt+20),3,mh)==0 && MEM32(other)==handles[i];
        }
        for (unsigned i=0;i<513;i++) ok &= hle_call_guest(MEM32(mvt+8),1,&many[i])==0;
        ok &= material_live==0 && material_capacity==0 && !materials;
        ok &= hle_call_guest(MEM32(d3vt+20),3,ma)==0 && MEM32(out)!=0;
        uint32_t revived=MEM32(out);
        ok &= hle_call_guest(MEM32(mvt+8),1,&revived)==0 && material_live==0;
        fprintf(stderr,"[材质池 513 对象、扩容、句柄与释放] %s\n",ok?"通过":"失败");
        uint32_t cap=hle_scratch(256); memset(hle_ptr(cap),0,256); MEM32(cap)=252; MEM32(cap+252)=0x12345678;
        uint32_t gc[]={dev,cap,0}; ok &= hle_call_guest(MEM32(devvt+12),3,gc)==0 && MEM32(cap+156)==0x400 && MEM32(cap+160)==0x400 && MEM32(cap+252)==0x12345678;
        fprintf(stderr,"[Material3 数据、句柄与 Device3 GetCaps] %s\n",ok?"通过":"失败");
        /* 状态记录与回读必须保持原始位模式；不同纹理阶段彼此隔离。 */
        uint32_t sr[]={dev,7,1}, gr[]={dev,7,other};
        ok &= hle_call_guest(MEM32(devvt+88),3,sr)==0 && hle_call_guest(MEM32(devvt+84),3,gr)==0 && MEM32(other)==1;
        uint32_t sl[]={dev,2,0x004c4c4c}, gl[]={dev,2,other};
        ok &= hle_call_guest(MEM32(devvt+96),3,sl)==0 && hle_call_guest(MEM32(devvt+92),3,gl)==0 && MEM32(other)==0x004c4c4c;
        uint32_t st[]={dev,0,1,4}, gt[]={dev,0,1,other};
        ok &= hle_call_guest(MEM32(devvt+160),4,st)==0;
        st[1]=1; st[3]=2; ok &= hle_call_guest(MEM32(devvt+160),4,st)==0;
        ok &= hle_call_guest(MEM32(devvt+156),4,gt)==0 && MEM32(other)==4;
        gt[1]=1; ok &= hle_call_guest(MEM32(devvt+156),4,gt)==0 && MEM32(other)==2;
        gt[1]=8; ok &= hle_call_guest(MEM32(devvt+156),4,gt)==E_INVALIDARG;
        fprintf(stderr,"[Device3 渲染、光照与纹理阶段状态记录] %s\n",ok?"通过":"失败");
        /* 变换矩阵的原始16个浮点位模式必须保持，拒绝非法类型及非有限输入。 */
        uint32_t matx=hle_scratch(68); uint32_t mx[17]={0x3f800000,0,0,0,0,0x3f800000,0,0,0,0,0x3f800000,0,0x40000000,0,0,0x3f800000,0x12345678};
        memcpy(hle_ptr(matx),mx,sizeof(mx)); uint32_t tm[]={dev,2,matx};
        ok &= hle_call_guest(MEM32(devvt+100),3,tm)==0;
        memset(hle_ptr(matx),0,64);
        ok &= hle_call_guest(MEM32(devvt+104),3,tm)==0 && !memcmp(hle_ptr(matx),mx,sizeof(mx));
        tm[1]=0; ok &= hle_call_guest(MEM32(devvt+100),3,tm)==E_INVALIDARG;
        fprintf(stderr,"[Device3 变换矩阵记录] %s\n",ok?"通过":"失败");
        ok &= hle_call_guest(MEM32(devvt+8),1,&dev)==1;
        ok &= hle_call_guest(MEM32(d3vt+8),1,&d3)==3;
        ok &= hle_call_guest(MEM32(vt+8),1,&front)==0 && color_pair.device!=NULL && surfaces[1].refs==2;
        for (unsigned k=0;k<16;k++) ok &= !clippers[k].refs;
        ok &= hle_call_guest(MEM32(vt+8),1,&back)==1 && color_pair.device && surfaces[2].depth;
        /* 只在回归探针等待，确保深度清除命令执行完毕；正常启动和绘制不强制同步。 */
        ok &= SDL_WaitForGPUIdle(color_pair.device);
        ok &= hle_call_guest(MEM32(devvt+8),1,&dev)==0 && !color_pair.device && !surface_owner;
        fprintf(stderr,"[D3D3、D16 与 Device3 生命周期] %s\n",ok?"通过":"失败");
        fprintf(stderr,"[Surface GPU 资源及引用生命周期] %s\n",ok?"通过":"失败");
    }
    ok &= hle_call_guest(MEM32(table+8),1,&obj4)==1;
    ok &= hle_call_guest(MEM32(MEM32(obj)+8),1,&obj)==0;
    hle_scratch_release(mark);
    fprintf(stderr,"[DirectDraw 显示模式及协作 ABI] %s\n",ok?"通过":"失败");
    return !ok;
}
