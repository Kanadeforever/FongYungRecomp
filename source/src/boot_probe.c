/* SPDX-License-Identifier: GPL-3.0-only */
/* 原版游戏的无界面启动探针。宿主执行生成的 64 位 C 代码。 */
#include <stdint.h>
#include <ctype.h>
#include <errno.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#endif
#include <stdatomic.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win32hle.h"
#include "pe_loader.h"
#include "text_codec.h"
#include "gpu_targets.h"

/* 跟踪只用于诊断；实际发行的性能测试不应开启逐函数记录。 */
static unsigned long long entered;
static unsigned known, missing;
static bool trace_assets;
/* 只记键选择和场景换代。镜头对象及过场仍由原版管理。 */
/* 随机判定开关只在开发菜单切换，脚本战斗继续调用原版入口。 */
static bool random_encounters=true;
int fy_random_encounters_enabled(void) { return random_encounters; }

static unsigned scene_generation,camera_applied;
static unsigned camera_mode;

/* 战斗开始后由独立计时器写日志，主线程卡住时也能留下最后访问的原版函数。 */
static SDL_TimerID battle_timer;
static _Atomic uint32_t battle_last_function, battle_frames;

static Uint32 SDLCALL report_battle_progress(void *context, SDL_TimerID timer, Uint32 interval) {
    (void)context;
    (void)timer;
    fprintf(stderr,"[战斗采样] 帧=%u 最近原版函数=%08X\n",
        atomic_load_explicit(&battle_frames,memory_order_relaxed),
        atomic_load_explicit(&battle_last_function,memory_order_relaxed));
    return interval;
}

/* 从原版入口计到下一次三维呈现，区分读档、战斗准备和战斗场景初始化。 */
static Uint64 logic_steps;
static Uint64 load_start,battle_start,battle_scene_start;
static void report_loading(Uint64 *start,const char *name) {
    if (!*start) return;
    fprintf(stderr,"[加载计时] %s至三维呈现=%llu毫秒\n",name,(unsigned long long)(SDL_GetTicks()-*start));
    *start=0;
}
void fy_battle_frame_presented(int scene) {
    if (scene) {
        report_loading(&load_start,"读档");
        report_loading(&battle_start,"战斗入口");
        report_loading(&battle_scene_start,"战斗场景初始化");
    }
    if (battle_timer) atomic_fetch_add_explicit(&battle_frames,1,memory_order_relaxed);
}
/* 供 Windows 异常记录定位当前重编译函数。 */
unsigned fy_current_function(void) { return g_cur_func; }
static _Thread_local recomp_ehframe_t *frames;
void recomp_trace_enter(uint32_t va) {
    ++entered;
    if (va==0x004A3800) logic_steps+=MEM32(g_esp+4);
    if (va==0x004AD2D0) load_start=SDL_GetTicks();
    if (va==0x004AABF0) battle_start=SDL_GetTicks();
    if (va==0x004586F0) battle_scene_start=SDL_GetTicks();
    if (va==0x004A96E0 || va==0x004AA590) {
        extern void fy_invalidate_movement_view(void);
        ++scene_generation;
        fy_invalidate_movement_view();
    }
    if (va==0x004AABF0 || va==0x004586F0)
        fprintf(stderr,"[战斗入口] 原版函数=%08X\n",va);
    if ((va==0x004AABF0 || va==0x004586F0) && !battle_timer) {
        atomic_store_explicit(&battle_last_function,va,memory_order_relaxed);
        battle_timer=SDL_AddTimer(5000,report_battle_progress,NULL);
        if (!battle_timer) fprintf(stderr,"[战斗采样] 无法启动计时器：%s\n",SDL_GetError());
    }
    if (battle_timer) atomic_store_explicit(&battle_last_function,va,memory_order_relaxed);
    /* 原版已准备好参数。追踪只读取三个已核对入口的第一个栈参数。 */
    if (trace_assets) {
        if (va==0x004AD2D0) {
            fprintf(stderr,"[资产追踪] 读档槽=%u\n",MEM32(g_esp+4));
        } else if (va==0x004A96E0 || va==0x004A4CF0 || va==0x00492D60) {
            uint32_t name=MEM32(g_esp+4);
            if (name) fprintf(stderr,"[资产追踪] %s %.80s\n",
                va==0x00492D60?"脚本":"场景",(char*)hle_ptr(name));
        }
    }
    if (va == 0x004B4461u || va == 0x004113D0u || va == 0x00412EF0u)
        fprintf(stderr, "[启动里程碑] VA=%08X 进入次数=%llu\n", va, entered);
}
/* 登记宿主跳转帧，正常返回时移除；尚不实现 Guest 异常分派。 */
void recomp_eh_push(recomp_ehframe_t *f) { f->prev = frames; frames = f; }
void recomp_eh_pop(recomp_ehframe_t *f) {
    if (frames != f) hle_fatal("Guest 异常帧顺序不一致 VA=%08X", g_cur_func);
    frames = f->prev;
}
/* 缺失指令/异常必须报告并终止，不伪造执行结果。 */
static void trap(uint32_t code, uint32_t va) {
    hle_fatal("尚未实现 Guest 异常 code=%08X VA=%08X caller=%08X", code, va, g_cur_func);
}
static void unwind(void) { hle_fatal("尚未实现 RtlUnwind VA=%08X", g_cur_func); }
/* MFC 在静态初始化时登记跨窗口消息；不创建窗口也能正确返回稳定且唯一的编号。
 * 此诊断宿主仅运行一个进程，消息名的跨进程共享暂不实现。 */
static char *message_names[0x4000];
static unsigned message_count;
static void register_message(void) {
    const char *name = ASTR(0);
    if (!name || !*name) { hle_set_last_error(87); RET(0, 1); }
    for (unsigned i = 0; i < message_count; ++i)
        if (!strcmp(message_names[i], name)) RET(0xC000u + i, 1);
    if (message_count == 0x4000u) { hle_set_last_error(8); RET(0, 1); }
    char *copy = strdup(name);
    if (!copy) { hle_set_last_error(8); RET(0, 1); }
    message_names[message_count] = copy;
    RET(0xC000u + message_count++, 1);
}
/* 无界面宿主的虚拟显示描述：采用经典32像素图标及96 DPI。
 * 这里只提供已验证的系统查询，不宣称创建真实 SDL 窗口或 GPU 资源。 */
static unsigned desktop_dc_refs;
#define DESKTOP_DC 0x0DC00001u
static void get_system_metrics(void) {
    uint32_t n = A32(0);
    /* 经典界面度量来自同一套虚拟显示配置，不依赖真实桌面。 */
    switch (n) {
        case 2: case 3: RET(16,1); /* 滚动条 */
        case 4: RET(19,1); /* 标题栏 */
        case 5: case 6: RET(1,1); /* 边框 */
        case 7: case 8: RET(3,1); /* 对话框边框 */
        case 11: case 12: case 13: case 14: RET(32,1); /* 图标和光标 */
        case 32: case 33: RET(4,1); /* 可调整大小边框 */
    }
    hle_fatal("未实现的 GetSystemMetrics index=%u caller=%08X", n,g_cur_func);
}
static void get_dc(void) {
    if (A32(0)) hle_fatal("无界面宿主尚不支持窗口 DC caller=%08X",g_cur_func);
    ++desktop_dc_refs;
    RET(DESKTOP_DC,1);
}
static void get_device_caps(void) {
    if (A32(0) != DESKTOP_DC || !desktop_dc_refs) hle_fatal("无效的诊断 DC");
    uint32_t n = A32(1);
    if (n == 88 || n == 90) RET(96,2);  /* LOGPIXELSX / LOGPIXELSY */
    hle_fatal("未实现的 GetDeviceCaps index=%u caller=%08X", n,g_cur_func);
}
int fy_font_dc_active(uint32_t dc) { return dc==DESKTOP_DC && desktop_dc_refs; }
void fy_font_dc_released(void);
int fy_font_delete(uint32_t h);
int fy_bitmap_delete(uint32_t h);
int fy_bitmap_test(void);
int fy_mci_test(void);
int fy_mmio_test(void);
static void release_dc(void) {
    if (A32(0) || A32(1) != DESKTOP_DC || !desktop_dc_refs) RET(0,2);
    --desktop_dc_refs;
    if (!desktop_dc_refs) fy_font_dc_released();
    RET(1,2);
}
/* 系统画刷是只读的系统对象，不执行绘制。各颜色编号对应稳定的 Guest 句柄。
 * 颜色为 COLORREF（低字节为红色），使用明确的经典主题配色。 */
static int sys_color(uint32_t n, uint32_t *color) {
    switch (n) {
        case 6: case 18: *color=0; return 1; /* 窗框、按钮文字 */
        case 15: *color=0xC0C0C0; return 1; /* 按钮面 */
        case 16: *color=0x808080; return 1; /* 按钮阴影 */
        case 20: *color=0xFFFFFF; return 1; /* 按钮高亮 */
        default: return 0;
    }
}
static void get_sys_color(void) {
    uint32_t c;
    if (!sys_color(A32(0),&c)) hle_fatal("未实现的 GetSysColor index=%u",A32(0));
    RET(c,1);
}
static void get_sys_color_brush(void) {
    uint32_t c,n=A32(0);
    if (!sys_color(n,&c)) hle_fatal("未实现的 GetSysColorBrush index=%u",n);
    RET(0x0DC10000u+n,1);
}
/* 仅登记已知系统光标的资源标识；将来由 SDL 窗口层创建和呈现对应光标。
 * 不处理自定义资源，不模拟鼠标位置或返回假绘制成功。 */
static void load_cursor(void) {
    uint32_t id=A32(1);
    if (!A32(0) && (id==32512 || id==32514 || id==32515)) RET(0x0DC20000u+id,2);
    hle_fatal("未实现的 LoadCursorA hinst=%08X resource=%08X",A32(0),id);
}
/* PE 图标组只保存图像编号；先找到组，再验证对应图像的 DIB。
 * 此处保留可验证的资源句柄供窗口层使用，不把 Guest 地址当成宿主指针。 */
static uint32_t icon_group_id, icon_data_va, icon_data_size;
static void load_icon(void) {
    uint32_t mod=A32(0), id=A32(1), size=0;
    if (mod!=0x400000u || id>=0x10000u) hle_fatal("尚未实现的 LoadIconA module=%08X id=%08X",mod,id);
    fprintf(stderr,"[图标请求] module=%08X id=%u\n",mod,id);
    uint32_t group=hle_find_resource(mod,id,14);
    uint32_t data=group ? hle_resource_data(mod,group,&size) : 0;
    if (!data || size<6 || MEM16(data)!=0 || MEM16(data+2)!=1) { hle_set_last_error(1814); RET(0,2); }
    uint32_t count=MEM16(data+4), best=0, best_size=0, best_bpp=0;
    if (count>(size-6)/14) hle_fatal("图标组目录越界");
    for (uint32_t i=0;i<count;i++) {
        uint32_t e=data+6+i*14, n=0;
        uint32_t res=hle_find_resource(mod,MEM16(e+12),3);
        uint32_t image=res ? hle_resource_data(mod,res,&n) : 0;
        /* 本游戏的图标为 32x32、4 或 8 位调色板 DIB，带透明掩码。 */
        if (!image || n<40 || n!=MEM32(e+8) || MEM32(image)!=40 || MEM32(image+4)!=32 || MEM32(image+8)!=64 || MEM16(image+12)!=1 || MEM32(image+16)!=0) continue;
        uint32_t bpp=MEM16(image+14), colors=MEM32(image+32);
        if (bpp!=4 && bpp!=8) continue;
        if (!colors) colors=1u<<bpp;
        if (colors>(1u<<bpp) || n<40+4*colors+32*4*bpp+128) continue;
        if (bpp>best_bpp) { best=image; best_size=n; best_bpp=bpp; }
    }
    if (!best) hle_fatal("没有可用的 PE 图标资源 id=%u",id);
    if (icon_group_id && icon_group_id!=id) hle_fatal("尚未实现多图标组句柄");
    icon_group_id=id; icon_data_va=best; icon_data_size=best_size;
    fprintf(stderr,"[PE 图标] group=%u image=%08X size=%u bpp=%u\n",id,best,best_size,best_bpp);
    RET(0x0DC30000u+id,2);
}
/* 原版 PE 没有 RT_BITMAP 资源。按真实资源目录查询；缺失返回 NULL，
 * 若其他版本存在位图，必须实现解码再返回句柄，不得虚构位图。 */
static void load_bitmap(void) {
    uint32_t mod=A32(0), name=A32(1);
    if (!mod || name>=0x10000u) hle_fatal("尚未实现的 LoadBitmapA module=%08X name=%08X",mod,name);
    if (hle_find_resource(mod,name,2)) hle_fatal("存在 RT_BITMAP，尚未实现位图解码");
    fprintf(stderr,"[PE 位图] module=%08X id=%u 不存在\n",mod,name);
    hle_set_last_error(1814); RET(0,2);
}
/* 画刷保存 COLORREF，不创建 GPU 资源。句柄与系统画刷分离，失效后不可再引用。 */
static struct { uint32_t color; int live; } brushes[64];
static unsigned next_brush;
static void create_brush(void) {
    if (next_brush==64) { hle_set_last_error(8); RET(0,1); }
    unsigned i=next_brush++;
    brushes[i].color=A32(0); brushes[i].live=1;
    fprintf(stderr,"[画刷] color=%08X handle=%08X\n",brushes[i].color,0x0DC40000u+i);
    RET(0x0DC40000u+i,1);
}
static void delete_object(void) {
    uint32_t h=A32(0);
    if (h>=0x0DC40000u && h<0x0DC40000u+next_brush) {
        unsigned i=h-0x0DC40000u;
        if (!brushes[i].live) RET(0,1);
        brushes[i].live=0; RET(1,1);
    }
    int bitmap=fy_bitmap_delete(h);
    if (bitmap>=0) RET(bitmap,1);
    int font=fy_font_delete(h);
    if (font>=0) RET(font,1);
    hle_fatal("尚未实现的 DeleteObject handle=%08X",h);
}
/* WNDCLASSEXA 在 Guest 中固定为 48 字节。只登记类和回调，实际窗口由下方 SDL3 适配函数创建。
 * 保存独立副本，原版栈返回后不再引用原结构体。当前游戏只需一个主窗口类。 */
static uint32_t window_class[12];
static char window_class_name[256];
static int class_live;
static SDL_Window *main_window;
static int logical_w,logical_h;
static void register_class(void) {
    uint32_t p=A32(0);
    if (!p || MEM32(p)!=48 || !MEM32(p+8) || !MEM32(p+40)) { hle_set_last_error(87); RET(0,1); }
    if (class_live) { hle_set_last_error(1410); RET(0,1); }
    if (!recomp_lookup(MEM32(p+8))) hle_fatal("窗口类回调未在分派表中");
    const char *name=hle_ptr(MEM32(p+40));
    if (!name || !*name || strnlen(name,sizeof(window_class_name))>=sizeof(window_class_name)) { hle_set_last_error(87); RET(0,1); }
    memcpy(window_class_name,name,strlen(name)+1);
    for (unsigned i=0;i<12;i++) window_class[i]=MEM32(p+4*i);
    class_live=1;
    fprintf(stderr,"[窗口类] proc=%08X style=%08X brush=%08X\n",window_class[2],window_class[1],window_class[8]);
    RET(0xC100u,1);
}
static void unregister_class(void) {
    uint32_t name=A32(0), instance=A32(1);
    if (!class_live || instance!=window_class[5] || !name || (name<0x10000u ? name!=0xC100u : strcmp(hle_ptr(name),window_class_name)!=0)) { hle_set_last_error(1411); RET(0,2); }
    if (main_window) { hle_set_last_error(1412); RET(0,2); }
    class_live=0; RET(1,2);
}
/* 本诊断进程没有创建任何实际窗口；FindWindowA 只在首次启动的单实例检查使用。
 * 不能用于未来有窗口的宿主；正式 SDL 层需要按窗口类和标题查找自身的窗口。 */
static void find_window(void) {
    if (g_cur_func!=0x004AE9F0u || A32(0) || !A32(1)) hle_fatal("尚未支持的 FindWindowA 查询");
    fprintf(stderr,"[单实例检查] 独立无界面宿主尚无窗口\n");
    RET(0,2);
}
/* 真实 SDL3 窗口对象与 Guest HWND 分离。无界面诊断只允许创建隐藏的
 * dummy/offscreen 窗口，不会报告可见窗口或 GPU 绘制成功。 */
#define MAIN_HWND 0x0DC50001u
static uint32_t window_proc;
/* 单窗口诊断中的 Guest 鼠标捕获归属；offscreen 不存在物理桌面捕获。 */
static uint32_t capture_hwnd;
/* Win32 使用有符号显示计数；只在跨越零时修改 SDL 光标状态。
 * 诊断驱动没有可见鼠标，仍保存与原版调用一致的计数。 */
static int32_t cursor_count;
static void show_cursor(void) {
    int32_t old=cursor_count;
    if (A32(0)) { if (cursor_count<INT32_MAX) ++cursor_count; }
    else { if (cursor_count>INT32_MIN) --cursor_count; }
    if ((old<0)!=(cursor_count<0)) {
        if (!(cursor_count<0?SDL_HideCursor():SDL_ShowCursor())) hle_fatal("SDL 光标状态修改失败：%s",SDL_GetError());
    }
    RET((uint32_t)cursor_count,1);
}
static int sdl_initialized;
/* GPU 路径是显式独立实验；默认 dummy 启动仍不需要 GPU。 */
int fy_gpu_boot_enabled;
/* 桌面运行仅在显式 --desktop-boot 下开启，避免自动切换现有回归路径。 */
static int desktop_boot_enabled;
#ifdef _WIN32
/* 只有显式传入 --dev 的桌面启动才启用开发菜单。 */
static bool developer_mode_enabled;
#endif
/* 桌面模式使用 EXE 旁的本地资产和 OGG。原始启动诊断保留对光驱的请求。 */
int fy_uses_local_media(void) { return desktop_boot_enabled; }

extern void fy_ddraw_release_window(void);
/* 配置控制宿主窗口和 GPU 尺寸。Guest 窗口及输入始终以原版逻辑坐标工作。 */
static struct {
    bool borderless;
    int window_scale,render_scale,aspect_w,aspect_h;
    bool mouse_grab,vsync;
    unsigned fps_limit;
} display={false,1,-1,16,9,false,true,0};
static int render_w,render_h,window_render_h;
static bool fullscreen_requested;

static char *trim_display(char *s) {
    while (isspace((unsigned char)*s)) ++s;
    size_t n=strlen(s);
    while (n && isspace((unsigned char)s[n-1])) s[--n]=0;
    return s;
}

/* [display] 只接受文档列出的显示选项。错误项明确写日志，保留该项默认值。 */
static void load_display_config(void) {
    const char *path="../FongYungRecomp.toml";
    FILE *file=fopen(path,"r");
    if (!file && errno==ENOENT) {
        /* 排他创建，其他进程先写入时不会覆盖现有配置。 */
#ifdef _WIN32
        int fd=_open(path,_O_CREAT|_O_EXCL|_O_WRONLY|_O_BINARY,_S_IREAD|_S_IWRITE);
        FILE *created=fd>=0?_fdopen(fd,"wb"):NULL;
        if (fd>=0 && !created) _close(fd);
#else
        FILE *created=fopen(path,"wbx");
#endif
        if (created) {
            bool ok=fputs(
                "[display]\r\n"
                "# 垂直同步开启时由显示器控制呈现，忽略下方的帧率上限。\r\n"
                "vsync = true\r\n"
                "\r\n"
                "# 关闭垂直同步后生效。0 表示不限帧，正整数限制每秒三维绘制次数。\r\n"
                "fps_limit = 0\r\n"
                "\r\n"
                "# 启动模式：\"windowed\" 为窗口，\"borderless\" 为主显示器无边框全屏。F11 可临时切换。\r\n"
                "mode = \"windowed\"\r\n"
                "\r\n"
                "# 窗口大小倍率，填写 1 到 10 的整数。以 480 像素为高度基准，过大时缩到桌面可用范围。\r\n"
                "window_scale = 1\r\n"
                "\r\n"
                "# 窗口和窗口模式下的三维画面宽高比，例如 \"16:9\"、\"4:3\" 或 \"21:9\"。\r\n"
                "# 填写双引号内的两个 1 到 100 的整数，宽高比范围为 1:2 到 4:1。无边框模式使用桌面比例。\r\n"
                "aspect = \"16:9\"\r\n"
                "\r\n"
                "# 内部渲染高度。auto 使用启动窗口高度，全屏使用桌面高度。\"desktop\" 使用主显示器的桌面高度，也可填写整数 1 到 10，表示 480 像素的倍数。\r\n"
                "render_scale = \"auto\"\r\n"
                "\r\n"
                "# 鼠标限制在游戏窗口内。true 开启，false 关闭。窗口失焦时 SDL 解除限制。\r\n"
                "mouse_grab = false\r\n",created)>=0;
            if (fclose(created)) ok=false;
            if (ok) fprintf(stderr,"[显示配置] 已生成 EXE 同目录的 FongYungRecomp.toml\n");
            else fprintf(stderr,"[显示配置] 无法完整写入默认配置\n");
        } else if (errno!=EEXIST) fprintf(stderr,"[显示配置] 无法生成配置，使用内置默认值\n");
        file=fopen(path,"r");
    }
    if (!file) {
        if (errno!=ENOENT) fprintf(stderr,"[显示配置] 无法读取配置，采用默认值\n");
        return;
    }
    bool section=false;
    char row[256];
    for (unsigned line=1;fgets(row,sizeof(row),file);++line) {
        char *comment=strchr(row,'#');
        if (comment) *comment=0;
        char *key=trim_display(row);
        if (line==1 && !strncmp(key,"\xef\xbb\xbf",3)) key=trim_display(key+3);
        if (*key=='[') {
            section=!strcmp(key,"[display]");
            continue;
        }
        if (!section || !*key) continue;
        char *value=strchr(key,'=');
        if (value) {
            *value++=0;
            key=trim_display(key); value=trim_display(value);
            if (!strcmp(key,"mode")) {
                if (!strcmp(value,"\"windowed\"") || !strcmp(value,"\"borderless\"")) {
                    display.borderless=!strcmp(value,"\"borderless\"");
                    continue;
                }
            } else if (!strcmp(key,"vsync")) {
                if (!strcmp(value,"true") || !strcmp(value,"false")) {
                    display.vsync=!strcmp(value,"true");
                    continue;
                }
            } else if (!strcmp(key,"fps_limit")) {
                char *end;
                long limit=strtol(value,&end,10);
                if (end!=value && !*end && limit>=0 && limit<=1000000000) {
                    display.fps_limit=(unsigned)limit;
                    continue;
                }
            } else if (!strcmp(key,"mouse_grab")) {
                if (!strcmp(value,"true") || !strcmp(value,"false")) {
                    display.mouse_grab=!strcmp(value,"true");
                    continue;
                }
            } else if (!strcmp(key,"aspect")) {
                int w,h,consumed=0;
                if (sscanf(value,"\"%d:%d\"%n",&w,&h,&consumed)==2 && w>0 && w<=100 && h>0 && h<=100 &&
                    w*2>=h && w<=h*4 && consumed && !value[consumed]) {
                    display.aspect_w=w; display.aspect_h=h;
                    continue;
                }
            } else if (!strcmp(key,"render_scale") && !strcmp(value,"\"desktop\"")) {
                display.render_scale=0;
                continue;
            } else if (!strcmp(key,"render_scale") && !strcmp(value,"\"auto\"")) {
                display.render_scale=-1;
                continue;
            } else if (!strcmp(key,"render_scale") || !strcmp(key,"window_scale")) {
                char *end;
                long scale=strtol(value,&end,10);
                if (!*end && scale>=1 && scale<=10) {
                    if (!strcmp(key,"window_scale")) display.window_scale=(int)scale;
                    else display.render_scale=(int)scale;
                    continue;
                }
            }
        }
        fprintf(stderr,"[显示配置] 第 %u 行无效，保留现有值\n",line);
    }
    fclose(file);
}

/* 仅在窗口绑定后设置交换链。部分驱动只支持同步模式，按实际生效值调度。 */
void fy_configure_present(SDL_GPUDevice *device,SDL_Window *window) {
    const char *mode="VSYNC";
    if (!display.vsync) {
        SDL_GPUPresentMode selected=SDL_GPU_PRESENTMODE_IMMEDIATE;
        if (!SDL_WindowSupportsGPUPresentMode(device,window,selected))
            selected=SDL_GPU_PRESENTMODE_MAILBOX;
        if (SDL_WindowSupportsGPUPresentMode(device,window,selected) &&
            SDL_SetGPUSwapchainParameters(device,window,SDL_GPU_SWAPCHAINCOMPOSITION_SDR,selected))
            mode=selected==SDL_GPU_PRESENTMODE_IMMEDIATE?"IMMEDIATE":"MAILBOX";
        else {
            display.vsync=true;
            fprintf(stderr,"[交换链] 驱动无法关闭同步，使用默认 VSYNC\n");
        }
    }
    fprintf(stderr,"[交换链] 模式=%s 帧率上限=%u（同步时忽略，0 为不限）\n",
        mode,display.vsync?0:display.fps_limit);
}

/* 返回负数沿用原版定时器，零跳过本次绘制，正数只执行一次绘制。
 * 到期前继续轮询其他任务，低帧率限制也不会让游戏逻辑跟着减速。 */
int fy_render_due(void) {
    static Uint64 next;
    if (!desktop_boot_enabled) return -1;
    uint32_t game=MEM32(0x004E7508);
    if (!game || MEM32(game+8) || (SDL_GetWindowFlags(main_window)&SDL_WINDOW_MINIMIZED)) {
        next=0;
        return -1;
    }
    if (display.vsync || !display.fps_limit) return 1;
    Uint64 now=SDL_GetTicksNS(),period=1000000000ULL/display.fps_limit;
    if (now<next) return 0;
    // 保留小幅抖动的时间余量，长时间加载后从当前时刻重新计时。
    next=(now-next>=period?now:next)+period;
    return 1;
}

void fy_report_logic_steps(void) {
    static Uint64 previous;
    if (previous) fprintf(stderr,"[逻辑统计] 同期更新步数=%llu\n",(unsigned long long)(logic_steps-previous));
    previous=logic_steps;
}

void fy_desktop_render_extent(int *w,int *h) {
    if (desktop_boot_enabled) { *w=render_w; *h=render_h; }
}

/* 在场景外处理切换，静态菜单停在一帧时也能响应。 */
static void apply_fullscreen_request(void) {
    extern bool fy_fullscreen_switch_ready(void);
    if (!fullscreen_requested || !fy_fullscreen_switch_ready()) return;
    fullscreen_requested=false;
    bool before=(SDL_GetWindowFlags(main_window)&SDL_WINDOW_FULLSCREEN)!=0;
    const SDL_DisplayMode *desktop=SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    if (!desktop || !SDL_SetWindowFullscreen(main_window,!before)) {
        fprintf(stderr,"[显示配置] F11 无法切换：%s\n",SDL_GetError());
        return;
    }
    int h=display.render_scale>0?logical_h*display.render_scale:desktop->h;
    if (before && display.render_scale<0) h=window_render_h;
    int aw=before?display.aspect_w:desktop->w,ah=before?display.aspect_h:desktop->h;
    int w=(int)(((int64_t)h*aw+ah/2)/ah);
    extern bool fy_resize_desktop_targets(int w,int h);
    if (!fy_resize_desktop_targets(w,h)) {
        fprintf(stderr,"[显示配置] 无法创建 %dx%d 目标：%s\n",w,h,SDL_GetError());
        SDL_SetWindowFullscreen(main_window,before);
        return;
    }
    render_w=w; render_h=h;
    extern void fy_present_after_fullscreen_switch(void);
    fy_present_after_fullscreen_switch();
    fprintf(stderr,"[显示配置] F11 无边框=%d 内部渲染=%dx%d\n",!before,w,h);
}

SDL_Window *fy_desktop_window(void) { return desktop_boot_enabled ? main_window : NULL; }
/* 原版在读档失败时仍可能访问尚未生成的场景对象。先检查文件边界，
 * 确保调用原版前已经拿到完整目录。场景及角色恢复继续由原版处理。 */
static uint32_t save_read_le(const uint8_t *bytes,unsigned count) {
    uint32_t n=0;
    for (unsigned i=0;i<count;i++) n|=(uint32_t)bytes[i]<<(8*i);
    return n;
}

int fy_validate_save_slot(uint32_t slot) {
    char guest[48],host[1024];
    snprintf(guest,sizeof(guest),"save/WCSave%02u.sav",slot);
    FILE *file=slot<=99 && hle_host_path(guest,host,sizeof(host))?fopen(host,"rb"):NULL;
    bool valid=false;
    if (file) {
        uint8_t directory[84],first[72];
        long bytes=-1;
        if (!fseek(file,0,SEEK_END)) bytes=ftell(file);
        if (bytes>=(long)(sizeof(directory)+sizeof(first)) && !fseek(file,0,SEEK_SET) &&
            fread(directory,1,sizeof(directory),file)==sizeof(directory) &&
            fread(first,1,sizeof(first),file)==sizeof(first)) {
            uint32_t end=sizeof(directory);
            /* 旧版目录为六种状态块及一个结束条目，前两种固定布局由读档函数直接访问。 */
            valid=save_read_le(directory+6,2)==sizeof(first) &&
                  save_read_le(directory+12+6,2)>=0x22 &&
                  !memcmp(first,"WindCloud Save File Ver1.00",27);
            for (unsigned i=0;valid && i<7;i++) {
                const uint8_t *row=directory+12*i;
                uint32_t size=save_read_le(row+6,2);
                valid=save_read_le(row,2)==i+1 && save_read_le(row+8,4)==end &&
                      end+size<=(uint32_t)bytes && (i!=6 || !size);
                end+=size;
            }
            valid=valid && end==(uint32_t)bytes;
        }
        fclose(file);
    }
    if (!valid) {
        fprintf(stderr,"[存档校验] 拒绝载入槽 %u，文件缺失、截断或目录无效\n",slot);
        SDL_Window *window=fy_desktop_window();
        if (window) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,"无法读取存档",
            "存档缺失或内容不完整，请选择其他存档。",window);
    }
    return valid;
}

/* 无界面窗口仍有真实的更新区生命周期。这里只验证 WM_PAINT 消息及
 * PAINTSTRUCT 的32位 ABI，不创建 GDI 像素表面或假装渲染成功。 */
static int paint_pending, paint_active;
#define PAINT_DC 0x0DC00002u
static unsigned paint_dispatches, paint_pairs;
static void close_sdl(void) {
    if (battle_timer) { SDL_RemoveTimer(battle_timer); battle_timer=0; }
    if (main_window) { fy_ddraw_release_window(); SDL_DestroyWindow(main_window); main_window=NULL; }
    if (sdl_initialized) { SDL_Quit(); sdl_initialized=0; }
}
static uint32_t window_message(uint32_t msg,uint32_t wparam,uint32_t lparam) {
    uint32_t args[]={MAIN_HWND,msg,wparam,lparam};
    return hle_call_guest(window_proc,4,args);
}
static void default_window_proc(void) {
    if (!main_window || A32(0)!=MAIN_HWND) hle_fatal("无效窗口的 DefWindowProcA");
    /* 仅实现无界面窗口生命周期所需默认值，其他消息留作显式诊断。 */
    switch (A32(1)) {
        case 0x81: RET(1,4); /* WM_NCCREATE 允许继续创建 */
        case 1: case 2: case 0x18: case 0x82: case 0x215: RET(0,4); /* WM_CAPTURECHANGED 无额外默认操作 */
        case 0x0f: paint_pending=0; RET(0,4); /* 默认 WM_PAINT 验证更新区 */
        case 0x14: RET(0,4); /* 无实际背景绘制 */ /* 创建、销毁及非客户区销毁 */
        default: hle_fatal("尚未实现 DefWindowProcA msg=%08X",A32(1));
    }
}
/* Win32 捕获使按键释放仍发往原窗口。诊断中只有一个 Guest 窗口，
 * SDL 输入队列已经按该窗口路由；这里保存归属，不宣称物理桌面捕获。 */
static void set_capture(void) {
    if (!main_window || A32(0)!=MAIN_HWND) { hle_set_last_error(1400); RET(0,1); }
    uint32_t old=capture_hwnd;
    capture_hwnd=MAIN_HWND;
    RET(old,1);
}
static void get_capture(void) { RET(capture_hwnd,0); }
static void release_capture(void) {
    if (!capture_hwnd) RET(0,0);
    /* 先清空归属，再同步通知旧窗口；回调可安全查询 GetCapture。 */
    capture_hwnd=0;
    if (main_window) window_message(0x215,0,0);
    RET(1,0);
}
static void create_window(void) {
    uint32_t cls=A32(1), title=A32(2);
    int w=(int32_t)A32(6),h=(int32_t)A32(7);
    if (!class_live || !cls || (cls<0x10000u ? cls!=0xC100u : strcmp(hle_ptr(cls),window_class_name))) {
        hle_set_last_error(1407); RET(0,12);
    }
    if (main_window || A32(8) || A32(9) || A32(10)!=window_class[5] || w<=0 || h<=0 || w>16384 || h>16384)
        hle_fatal("不支持的窗口创建参数 style=%08X size=%dx%d",A32(3),w,h);
    /* 保留 Guest CP950 标题；只在 SDL 边界转换为 UTF-8。 */
    const uint8_t *raw=title?hle_ptr(title):(const uint8_t *)"";
    size_t len=strnlen((const char *)raw,256), size=0;
    uint8_t utf8[768];
    if (len==256 || fy_cp950_decode(raw,len,FY_UTF8,utf8,sizeof(utf8)-1,&size)!=FY_TEXT_OK)
        hle_fatal("窗口标题 CP950 解码失败");
    utf8[size]=0;
    if (!sdl_initialized) {
        /* 桌面模式交由 SDL 选择实际 X11 驱动，不自动退回 dummy/offscreen。 */
        if (!desktop_boot_enabled &&
            !SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER,fy_gpu_boot_enabled?"offscreen":"dummy",SDL_HINT_OVERRIDE))
            hle_fatal("无法设置 SDL 诊断视频驱动：%s",SDL_GetError());
        if (!SDL_Init(SDL_INIT_VIDEO))
            hle_fatal("SDL3 视频驱动初始化失败：%s",SDL_GetError());
        /* 桌面测试必须使用宿主的真实视频后端，禁止无界面回退。 */
#ifdef _WIN32
        if (desktop_boot_enabled && strcmp(SDL_GetCurrentVideoDriver(),"windows"))
            hle_fatal("桌面模式需要实际 Windows 视频驱动");
#else
        if (desktop_boot_enabled && strcmp(SDL_GetCurrentVideoDriver(),"x11") &&
            strcmp(SDL_GetCurrentVideoDriver(),"wayland"))
            hle_fatal("桌面模式需要实际 X11 或 Wayland 视频驱动");
#endif
        sdl_initialized=1; atexit(close_sdl);
    }
    /* 每次按游戏请求的尺寸创建新窗口，不保存桌面上的最大化或缩放状态。 */
    logical_w=w; logical_h=h;
    int width=w,height=h;
    SDL_DisplayID primary=0;
    if (desktop_boot_enabled) {
        load_display_config();
        primary=SDL_GetPrimaryDisplay();
        const SDL_DisplayMode *desktop=SDL_GetDesktopDisplayMode(primary);
        if (!desktop) hle_fatal("无法读取主显示器模式：%s",SDL_GetError());
        /* 先创建配置中的窗口尺寸，SDL 退出无边框全屏时会恢复此尺寸。 */
        height=h*display.window_scale;
        width=(height*display.aspect_w+display.aspect_h/2)/display.aspect_h;
        SDL_Rect usable;
        if (SDL_GetDisplayUsableBounds(primary,&usable) && (width>usable.w || height>usable.h)) {
            SDL_Rect fitted=fy_view_rect(usable.w,usable.h,display.aspect_w,display.aspect_h);
            width=fitted.w; height=fitted.h;
        }
        window_render_h=height;
        render_h=display.render_scale>0?h*display.render_scale:desktop->h;
        if (!display.borderless && display.render_scale<0) render_h=height;
        int aw=display.borderless?desktop->w:display.aspect_w,ah=display.borderless?desktop->h:display.aspect_h;
        render_w=(int)(((int64_t)render_h*aw+ah/2)/ah);
        fprintf(stderr,"[显示配置] 窗口=%dx%d 内部渲染=%dx%d 无边框=%d\n",width,height,render_w,render_h,display.borderless);
    }
    main_window=SDL_CreateWindow((const char *)utf8,width,height,SDL_WINDOW_HIDDEN |
        (desktop_boot_enabled?SDL_WINDOW_RESIZABLE:0));
    if (!main_window) hle_fatal("SDL3 窗口创建失败：%s",SDL_GetError());
    if (desktop_boot_enabled) {
        SDL_SetWindowPosition(main_window,SDL_WINDOWPOS_CENTERED_DISPLAY(primary),SDL_WINDOWPOS_CENTERED_DISPLAY(primary));
        if (display.borderless && !SDL_SetWindowFullscreen(main_window,true))
            hle_fatal("SDL3 无边框全屏失败：%s",SDL_GetError());
    }
    if (!SDL_GetWindowSize(main_window,&width,&height) || (!desktop_boot_enabled && (width!=w || height!=h)))
        hle_fatal("SDL3 窗口尺寸校验失败");
    /* SDL 在窗口失焦时释放系统鼠标约束，重新聚焦时恢复。 */
    if (desktop_boot_enabled && display.mouse_grab) {
        if (SDL_SetWindowMouseGrab(main_window,true))
            fprintf(stderr,"[鼠标锁定] 已启用\n");
        else fprintf(stderr,"[鼠标锁定] SDL 无法启用：%s\n",SDL_GetError());
    }
    fprintf(stderr,"[SDL3 窗口对象] %s %dx%d id=%u title=%s（%s）\n",SDL_GetCurrentVideoDriver(),width,height,SDL_GetWindowID(main_window),utf8,desktop_boot_enabled?"桌面":"无界面");
    window_proc=window_class[2];
    paint_pending=1; paint_active=0;
    /* CREATESTRUCTA 在 Guest ABI 中为12个 DWORD，不能使用宿主的指针宽度。
     * 复制原调用参数；创建回调期间有效，返回后释放临时内存。 */
    uint32_t fields[]={A32(11),A32(10),A32(9),A32(8),A32(7),A32(6),A32(5),A32(4),A32(3),title,cls,A32(0)};
    uint32_t mark=hle_scratch_mark(), cs=hle_scratch_copy(fields,sizeof(fields));
    fprintf(stderr,"[Guest 窗口消息] WM_NCCREATE VA=%08X\n",window_proc);
    uint32_t nc=window_message(0x81,0,cs);
    uint32_t cr=UINT32_MAX;
    if (nc) { fprintf(stderr,"[Guest 窗口消息] WM_CREATE\n"); cr=window_message(1,0,cs); }
    hle_scratch_release(mark);
    if (!nc || cr==UINT32_MAX) {
        window_message(0x82,0,0); fy_ddraw_release_window(); SDL_DestroyWindow(main_window); main_window=NULL; RET(0,12);
    }
    fprintf(stderr,"[Guest 窗口创建回调完成] HWND=%08X\n",MAIN_HWND);
    RET(MAIN_HWND,12);
}
/* ShowWindow 的返回值是原来的可见状态，不是成功标志。
 * 当前只实现原版请求的 SW_SHOWNORMAL 和诊断测试使用的 SW_HIDE。 */
static void show_window(void) {
    if (!main_window || A32(0)!=MAIN_HWND) { hle_set_last_error(1400); RET(0,2); }
    uint32_t command=A32(1);
    if (command>1) hle_fatal("尚未实现 ShowWindow command=%u",command);
    int was_visible=!(SDL_GetWindowFlags(main_window)&SDL_WINDOW_HIDDEN);
    if ((int)command!=was_visible) {
        if (!(command?SDL_ShowWindow(main_window):SDL_HideWindow(main_window))) hle_fatal("SDL3 窗口可见状态修改失败：%s",SDL_GetError());
        if (command) paint_pending=1;
        window_message(0x18,command,0);
    }
    fprintf(stderr,"[SDL3 窗口状态] 显示=%u（%s）\n",command,desktop_boot_enabled?"桌面":"无界面诊断");
    RET(was_visible,2);
}
/* 最大化只影响呈现，原版裁剪器和客户区始终使用同一套逻辑坐标。 */
int fy_window_extent(uint32_t hwnd, int *w, int *h) {
    if (!main_window || hwnd!=MAIN_HWND) return 0;
    *w=logical_w; *h=logical_h; return 1;
}
/* 读取 SDL 视频驱动报告的桌面模式，供 DirectDraw 的32位描述使用。
 * dummy/offscreen 的模式仅供诊断，不代表真实显示器。 */
int fy_display_mode(int *w, int *h, uint32_t *bits, uint32_t masks[3]) {
    if (!main_window) return 0;
    const SDL_DisplayMode *mode=SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(main_window));
    int bpp; uint32_t alpha;
    if (!mode || !SDL_GetMasksForPixelFormat(mode->format,&bpp,&masks[0],&masks[1],&masks[2],&alpha)) return 0;
    if (!masks[0] || !masks[1] || !masks[2]) return 0;
    *w=mode->w; *h=mode->h; *bits=SDL_BYTESPERPIXEL(mode->format)*8u;
    return *w>0 && *h>0 && (*bits==16 || *bits==24 || *bits==32);
}
int fy_ddraw_window_test(uint32_t hwnd);
static void get_client_rect(void) {
    int w,h; uint32_t *rect=APTR(1);
    if (!rect) { hle_set_last_error(87); RET(0,2); }
    if (!fy_window_extent(A32(0),&w,&h)) { hle_set_last_error(1400); RET(0,2); }
    rect[0]=rect[1]=0; rect[2]=(uint32_t)w; rect[3]=(uint32_t)h;
    RET(1,2);
}
static void begin_paint(void) {
    int w,h; uint32_t *ps=APTR(1);
    if (!ps || !fy_window_extent(A32(0),&w,&h) || paint_active)
        hle_fatal("无效或嵌套 BeginPaint");
    /* PAINTSTRUCT32 共64字节；无更新区时返回空矩形。 */
    memset(ps,0,64); ps[0]=PAINT_DC;
    if (paint_pending) { ps[4]=(uint32_t)w; ps[5]=(uint32_t)h; }
    paint_active=1; paint_pending=0;
    RET(PAINT_DC,2);
}
static void end_paint(void) {
    const uint32_t *ps=APTR(1);
    if (!main_window || A32(0)!=MAIN_HWND || !ps || !paint_active || ps[0]!=PAINT_DC)
        hle_fatal("EndPaint 缺少对应 BeginPaint");
    paint_active=0; ++paint_pairs; RET(1,2);
}
static void update_window(void) {
    if (!main_window || A32(0)!=MAIN_HWND) { hle_set_last_error(1400); RET(0,1); }
    if (paint_pending) {
        /* UpdateWindow 同步调用窗口过程，而不是把消息放入队列。 */
        ++paint_dispatches;
        window_message(0x0f,0,0);
        if (paint_pending || paint_active) hle_fatal("WM_PAINT 未完成更新区验证");
        fprintf(stderr,"[窗口绘制诊断] WM_PAINT 已返回，未执行像素绘制\n");
    }
    RET(1,1);
}
static void destroy_window(void) {
    if (!main_window || A32(0)!=MAIN_HWND) { hle_set_last_error(1400); RET(0,1); }
    if (capture_hwnd) { capture_hwnd=0; window_message(0x215,0,0); }
    window_message(2,0,0); window_message(0x82,0,0);
    fy_ddraw_release_window(); SDL_DestroyWindow(main_window); main_window=NULL; paint_pending=paint_active=0;
    RET(1,1);
}

extern const win32hle_shim fy_locale_shims[], fy_font_shims[];
void fy_ddraw_probe_init(void);
int fy_ddraw_probe_test(void);
int fy_font_probe_test(void);
int fy_audio_test(void);
int fy_gamepad_test(void);
int fy_ifc_mouse_test(void);
SDL_JoystickID fy_gamepad_attach_test(void);
/* RECT32 为四个有符号 32 位坐标；清零表示空矩形，不创建宿主资源。 */
static void set_rect_empty(void) {
    if (!A32(0)) RET(0,1);
    memset(APTR(0),0,16);
    RET(1,1);
}
static void set_rect(void) {
    if (!A32(0)) RET(0,5);
    for (unsigned i=0;i<4;i++) MEM32(A32(0)+4*i)=A32(i+1);
    RET(1,5);
}
/* 无界面诊断不播放系统提示音。明确返回失败，不虚报声音已播放；
 * 资源读取失败仍由原版自身处理，并保留文件路径诊断。 */
static void message_beep(void) {
    fprintf(stderr,"[系统提示音] type=%08X，无界面探针不播放\n",A32(0));
    RET(0,1);
}
static int rect_probe(void) {
    /* 使用前后哨兵验证只修改 RECT32 的 16 字节，包括负坐标。 */
    uint32_t mark=hle_scratch_mark(), p=hle_scratch(24), r=p+4;
    uint32_t args[]={r,0xFFFFFFF0u,3,12,40}, zero=0;
    MEM32(p)=0x11223344; MEM32(p+20)=0x55667788;
    int ok=hle_call_guest(hle_resolve("SetRect"),5,args)==1;
    for (unsigned i=0;i<4;i++) ok &= MEM32(r+4*i)==args[i+1];
    ok &= hle_call_guest(hle_resolve("SetRectEmpty"),1,&r)==1;
    for (unsigned i=0;i<4;i++) ok &= MEM32(r+4*i)==0;
    ok &= hle_call_guest(hle_resolve("SetRectEmpty"),1,&zero)==0;
    ok &= MEM32(p)==0x11223344 && MEM32(p+20)==0x55667788;
    hle_scratch_release(mark);
    fprintf(stderr,"[RECT32 ABI] 负坐标、清空、空指针、边界：%s\n",ok?"通过":"失败");
    return !ok;
}

/* 单线程消息队列：Guest MSG 是 VC6 的七个 DWORD，不能复制宿主结构体。
 * SDL 事件先转换为 Win32 消息，再由原版的 PeekMessage/DispatchMessage 消费。 */
typedef struct { uint32_t hwnd,msg,w,l,time,x,y; } FYMessage;
_Static_assert(sizeof(FYMessage)==28,"MSG32");
static FYMessage messages[256];
static unsigned message_count;
static uint32_t mouse_x,mouse_y,mouse_keys;
static uint8_t key_down[256], key_sources[256];
enum { KEY_KEYBOARD=1, KEY_WASD=2, KEY_GAMEPAD=4 };
static bool menu_pointer_enabled;
enum { FY_INPUT_FOCUS_LOST=0x7f01 };
static FYMessage last_message;
static bool enqueue_message(uint32_t hwnd,uint32_t msg,uint32_t w,uint32_t l) {
    if (message_count==sizeof(messages)/sizeof(messages[0])) return false;
    /* 高频鼠标只合并连续的移动。点击或按键之前的位置依然按原顺序交付。 */
    size_t index=message_count;
    if (msg==0x200 && index && messages[index-1].msg==msg &&
        messages[index-1].hwnd==hwnd && messages[index-1].w==w) --index;
    else ++message_count;
    messages[index]=(FYMessage){hwnd,msg,w,l,(uint32_t)SDL_GetTicks(),mouse_x,mouse_y};
    return true;
}
/* 同一方向允许 WASD、独立方向键和手柄并用。只有最后一个来源松开
 * 才发送释放事件。队列没有空间时保留来源状态，下次继续发送。 */
static bool update_input_key(uint32_t vk,unsigned source,bool pressed,bool repeat) {
    unsigned old=key_sources[vk], next=pressed?old|source:old&~source;
    if ((old==0)!=(next==0) || (pressed && repeat && (old&source))) {
        uint32_t lp=1u|(old?0x40000000u:0)|(pressed?0:0x80000000u);
        if (!enqueue_message(MAIN_HWND,pressed?0x100:0x101,vk,lp)) return false;
    }
    key_sources[vk]=next;
    return true;
}

/* SDL 键值与 Windows VK 不同，只映射原版或宿主使用的按键。 */
static uint32_t direction_alias(SDL_Keycode key) {
    switch (key) {
        case SDLK_A:return 0x25; case SDLK_W:return 0x26;
        case SDLK_D:return 0x27; case SDLK_S:return 0x28;
        default:return 0;
    }
}

static uint32_t virtual_key(SDL_Keycode key) {
    if (key>=SDLK_A && key<=SDLK_Z) return 'A'+key-SDLK_A;
    if (key>=SDLK_0 && key<=SDLK_9) return '0'+key-SDLK_0;
    if (key>=SDLK_F1 && key<=SDLK_F12) return 0x70+key-SDLK_F1;
    switch(key) {
        case SDLK_ESCAPE:return 0x1b; case SDLK_RETURN:case SDLK_KP_ENTER:return 0x0d;
        case SDLK_BACKSPACE:return 8; case SDLK_TAB:return 9; case SDLK_SPACE:return 32;
        case SDLK_LEFT:return 0x25; case SDLK_UP:return 0x26; case SDLK_RIGHT:return 0x27; case SDLK_DOWN:return 0x28;
        case SDLK_HOME:return 0x24; case SDLK_END:return 0x23; case SDLK_PAGEUP:return 0x21; case SDLK_PAGEDOWN:return 0x22;
        case SDLK_INSERT:return 0x2d; case SDLK_DELETE:return 0x2e;
        case SDLK_LSHIFT:case SDLK_RSHIFT:return 0x10;
        case SDLK_LCTRL:case SDLK_RCTRL:return 0x11;
        case SDLK_LALT:case SDLK_RALT:return 0x12;
        default:return 0;
    }
}
/* SDL 事件按窗口单位报告位置，先转成交换链像素，再反算原版坐标。
 * 黑边不触发按下；拖出画面时仍要把释放事件交给游戏，避免按键卡住。 */
static bool map_mouse(float x,float y) {
    int w,h,pw,ph;
    mouse_x=mouse_y=(uint32_t)-1;
    if (!SDL_GetWindowSize(main_window,&w,&h) || !SDL_GetWindowSizeInPixels(main_window,&pw,&ph)
        || w<=0 || h<=0) return false;
    SDL_Rect game=fy_view_rect(pw,ph,render_w?render_w:logical_w,render_h?render_h:logical_h);
    SDL_Rect view=fy_view_rect(game.w,game.h,logical_w,logical_h);
    view.x+=game.x; view.y+=game.y;
    float dx=x*pw/w-view.x,dy=y*ph/h-view.y;
    if (dx<0 || dy<0 || dx>=view.w || dy>=view.h) return false;
    mouse_x=(uint32_t)(dx*logical_w/view.w);
    mouse_y=(uint32_t)(dy*logical_h/view.h);
    return true;
}
static uint32_t mouse_lparam(void) { return (mouse_x&0xffffu)|((mouse_y&0xffffu)<<16); }
static uint32_t mouse_wparam(void) {
    return mouse_keys|(key_sources[0x10]?4u:0u)|(key_sources[0x11]?8u:0u);
}
/* 不注入任何虚构的启动键。队列满时保留剩余 SDL 事件，等原版消费后再处理。 */
/* 原版探索状态为 0，相机和角色对象均已挂接后才允许操作。
 * 菜单、战斗或过场期间不恢复镜头，等原版交回操控。 */
static uint32_t active_exploration_game(void) {
    if (!desktop_boot_enabled) return 0;
    uint32_t game=MEM32(0x004E7508);
    if (!game || MEM32(game)!=0) return 0;
    uint32_t scene=MEM32(game+0x30),actor=MEM32(game+0x34);
    return scene && actor && MEM32(scene+0x20) && MEM32(actor+0x1c)?game:0;
}

static uint32_t moving_actor;
static unsigned moving_scene;
static float keyboard_camera_aim[2];
static bool keyboard_camera_aim_valid;

/* 原版默认跟随镜头会用角色朝向转动。键盘转向时只跟随位置，避免方向和镜头互相追赶。 */
void fy_exploration_follow_aim(uint32_t game,uint32_t direction) {
    if (!game || !keyboard_camera_aim_valid || moving_scene!=scene_generation ||
        game!=active_exploration_game() || moving_actor!=MEM32(game+0x34)) return;
    memcpy(hle_ptr(direction),keyboard_camera_aim,sizeof(keyboard_camera_aim));
}

/* 用当前画面换算目标方向，沿用原版转向、步幅和碰撞。每个逻辑步都重新取样。 */
int fy_exploration_move(uint32_t actor) {
    uint32_t game=active_exploration_game();
    if (!game || actor!=MEM32(game+0x34)) {
        moving_actor=0;
        keyboard_camera_aim_valid=false;
        return -1;
    }
    /* 光标模式的方向键移动界面指针，释放角色的移动状态。 */
    if (menu_pointer_enabled) goto stop;
    int side=(key_sources[0x27]!=0)-(key_sources[0x25]!=0);
    int forward=(key_sources[0x26]!=0)-(key_sources[0x28]!=0);
    if (!side && !forward) goto stop;

    uint32_t model=MEM32(actor+0x18);
    if (!model) goto stop;
    float vectors[6]={0},target[2];
    uint32_t mark=hle_scratch_mark(), out=hle_scratch_copy(vectors,sizeof(vectors));
    uint32_t get[]={model,out,out+12,0};
    hle_call_guest(0x0042E850,4,get);
    memcpy(vectors,hle_ptr(out),sizeof(vectors));
    hle_scratch_release(mark);
    extern bool fy_screen_movement(const float *,int,int,float *);
    float fx=vectors[3],fy=vectors[4];
    if (hypotf(fx,fy)<0.0001f || !fy_screen_movement(vectors,side,forward,target)) goto stop;
    if (!keyboard_camera_aim_valid || moving_actor!=actor || moving_scene!=scene_generation) {
        keyboard_camera_aim[0]=fx;
        keyboard_camera_aim[1]=fy;
        keyboard_camera_aim_valid=true;
    }
    float angle=atan2f(fx*target[1]-fy*target[0],fx*target[0]+fy*target[1])*57.2957795f;
    if (fabsf(angle)>0.1f) {
        uint32_t turn[]={model,0,0,0,0,0};
        memcpy(&turn[1],&angle,sizeof(angle));
        hle_call_guest(0x00431E80,6,turn);
    }
    moving_actor=actor;
    moving_scene=scene_generation;
    return 0x26;

stop:
    if (moving_actor==actor && moving_scene==scene_generation && MEM32(actor+0x2c)==3) {
        /* 松键或镜头切换期间投影不可用时，按原版方式停止跑步。 */
        uint32_t saved=g_ecx, idle=0;
        g_ecx=actor;
        hle_call_guest(0x004A81A0,1,&idle);
        g_ecx=saved;
    }
    moving_actor=0;
    keyboard_camera_aim_valid=false;
    return 0;
}

#ifdef _WIN32
#include "dev_menu.h"
enum { FY_DEV_MENU_MESSAGE=0x7f00 };

/* 仅在角色与原版操作流程空闲时允许换场或打开测试模块。 */
static bool dev_exploration_idle(uint32_t game) {
    return game && !MEM32(game+8) && !MEM32(MEM32(game+0x34)+0x2c);
}

static uint32_t dev_finishable_battle(void) {
    uint32_t game=MEM32(0x004E7508),battle=MEM32(0x004E1A8C);
    if (!game || MEM32(game)!=1 || !battle || MEM32(battle)!=0x004C90E8 ||
        !MEM32(battle+0x38) || !MEM32(battle+0x110)) return 0;
    /* 原版正在等待指令、列表、目标或部位选择时，调用退出阶段不会打断敌我动画。 */
    switch (MEM32(battle+0x178)) {
        case 0x32: case 0x3c: case 0x3e: case 0x46: case 0x48:
        case 0x50: case 0x5a: case 0x6c: case 0x6e: return battle;
        default: return 0;
    }
}

static void open_developer_menu(void) {
    static bool in_menu;
    if (in_menu) return;
    in_menu=true;
    uint32_t game=active_exploration_game(),battle=dev_finishable_battle();
    bool exploring=dev_exploration_idle(game);
    uint32_t resource=exploring?MEM32(game+0x68):0;
    unsigned count=resource?MEM16(resource+0x70):0;
    uint32_t table=resource?MEM32(resource+0x160):0;
    if (count>512 || !table) count=0;
    uint32_t selected=fy_dev_menu(main_window,count?hle_ptr(table):NULL,count,exploring,battle!=0,random_encounters);
    in_menu=false;

    /* 原生弹出菜单期间可能发生焦点变化。恢复后核对目标对象仍属于同一场景。 */
    if (selected==FY_DEV_TOGGLE_ENCOUNTERS) {
        random_encounters=!random_encounters;
        fprintf(stderr,"[开发菜单] 随机遇敌=%s\n",random_encounters?"开启":"关闭");
        return;
    }
    if (selected==FY_DEV_FINISH_BATTLE && battle && battle==dev_finishable_battle()) {
        uint32_t saved=g_ecx,exit_phase=0xdc;
        /* 直接进入原版结束阶段，略过经验和掉落的计算，再由战斗更新完成淡出和返场。 */
        MEM32(battle+0x4e0)=1;
        g_ecx=battle;
        hle_call_guest(0x00463070,1,&exit_phase);
        g_ecx=saved;
        fprintf(stderr,"[开发菜单] 快速结束战斗\n");
        return;
    }
    if (!selected || !exploring || game!=active_exploration_game() || !dev_exploration_idle(game)) return;

    if (selected==FY_DEV_SYSTEM_MENU || selected==FY_DEV_MAP) {
        uint32_t vk=selected==FY_DEV_SYSTEM_MENU?0x70:9;
        fprintf(stderr,"[开发菜单] 打开%s\n",selected==FY_DEV_SYSTEM_MENU?"系统菜单":"小地图");
        window_message(0x100,vk,1);
        window_message(0x101,vk,0xc0000001u);
        return;
    }
    uint32_t saved=g_ecx;
    if (selected==FY_DEV_TEST_BATTLE) {
        /* 使用已验证的敌人编号，入场、敌人轮次及返场均交由原版处理。 */
        uint16_t enemies[4]={1,1,4,0};
        uint32_t mark=hle_scratch_mark(),args=hle_scratch_copy(enemies,sizeof(enemies));
        MEM32(game+8)=1;
        fprintf(stderr,"[开发菜单] 测试战斗 1,1,4\n");
        g_ecx=game;
        hle_call_guest(0x004AABF0,1,&args);
        hle_scratch_release(mark);
    } else if (selected>=FY_DEV_SCENE) {
        uint32_t code=selected-FY_DEV_SCENE,scene=code>>16,entrance=code&0xffff;
        if (scene<count && entrance) {
            uint32_t args[]={scene,entrance};
            fprintf(stderr,"[开发菜单] 场景编号=%u 入口=%u\n",scene+1,entrance);
            g_ecx=game;
            hle_call_guest(0x004AA780,2,args);
        }
    }
    g_ecx=saved;
}
#endif

/* 桌面手柄重用键盘消息，菜单、探索和战斗从同一处解释输入。
 * 一次接管第一个可用设备，拔出后允许接管另一台设备。 */
static SDL_Gamepad *desktop_gamepad;
static Uint64 next_gamepad_poll,next_gamepad_search,gamepad_repeat[4];
static bool gamepad_ready;
/* 前四项与原版 VK 方向键顺序一致，额外接受左摇杆及按住连发。 */
static const struct { uint8_t key; SDL_GamepadButton button; } gamepad_bindings[]={
    {0x25,SDL_GAMEPAD_BUTTON_DPAD_LEFT},{0x26,SDL_GAMEPAD_BUTTON_DPAD_UP},
    {0x27,SDL_GAMEPAD_BUTTON_DPAD_RIGHT},{0x28,SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {0x0d,SDL_GAMEPAD_BUTTON_SOUTH},{0x1b,SDL_GAMEPAD_BUTTON_EAST},
    {0x77,SDL_GAMEPAD_BUTTON_NORTH},{8,SDL_GAMEPAD_BUTTON_WEST},
    {0x70,SDL_GAMEPAD_BUTTON_START},{9,SDL_GAMEPAD_BUTTON_BACK},
    {0x10,SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
};

static void pump_gamepad(bool focused,bool exploring) {
    if (!desktop_boot_enabled || !SDL_WasInit(SDL_INIT_GAMEPAD)) return;
    Uint64 now=SDL_GetTicks();
    if (focused && now<next_gamepad_poll) return;
    next_gamepad_poll=now+16;
    if (desktop_gamepad && !SDL_GamepadConnected(desktop_gamepad)) {
        SDL_CloseGamepad(desktop_gamepad);
        desktop_gamepad=NULL;
        gamepad_ready=false;
        next_gamepad_search=now;
    }
    if (!desktop_gamepad && now>=next_gamepad_search) {
        int count=0;
        SDL_JoystickID *ids=SDL_GetGamepads(&count);
        for (int i=0;i<count && !desktop_gamepad;i++) desktop_gamepad=SDL_OpenGamepad(ids[i]);
        SDL_free(ids);
        if (desktop_gamepad) {
            const char *name=SDL_GetGamepadName(desktop_gamepad);
            fprintf(stderr,"[手柄] 桌面输入已连接 %s\n",name?name:"");
        }
        next_gamepad_search=now+250;
    }

    bool pressed[SDL_arraysize(gamepad_bindings)]={0};
    if (!focused) gamepad_ready=false;
    if (focused && desktop_gamepad) {
        /* 同轴上方向键优先。摇杆内圈设松开阈值，避免在死区边缘反复触发。 */
        int x=SDL_GetGamepadAxis(desktop_gamepad,SDL_GAMEPAD_AXIS_LEFTX);
        int y=SDL_GetGamepadAxis(desktop_gamepad,SDL_GAMEPAD_AXIS_LEFTY);
        int axis[]={-x,-y,x,y};
        for (unsigned i=0;i<SDL_arraysize(pressed);i++)
            pressed[i]=(gamepad_bindings[i].key!=0x10 || menu_pointer_enabled) &&
                SDL_GetGamepadButton(desktop_gamepad,gamepad_bindings[i].button);
        for (unsigned i=0;i<2;i++) {
            if (pressed[i] || pressed[i+2]) continue;
            for (unsigned j=i;j<4;j+=2) {
                bool held=(key_sources[gamepad_bindings[j].key]&KEY_GAMEPAD)!=0;
                pressed[j]=axis[j]>(held?10000:15000);
            }
        }
        if (!gamepad_ready) {
            /* 插入和重新聚焦时先等回中，避免仍握着的按键确认菜单。 */
            bool neutral=true;
            for (unsigned i=0;i<SDL_arraysize(pressed);i++) neutral &= !pressed[i];
            gamepad_ready=neutral;
        }
    }

    for (unsigned i=0;i<SDL_arraysize(gamepad_bindings);i++) {
        uint32_t vk=gamepad_bindings[i].key;
        bool was=(key_sources[vk]&KEY_GAMEPAD)!=0, down=gamepad_ready && pressed[i];
        if (down!=was) {
            if (update_input_key(vk,KEY_GAMEPAD,down,false) && i<4)
                gamepad_repeat[i]=now+(menu_pointer_enabled?160:300);
        } else if (i<4 && down && (!exploring || menu_pointer_enabled) && now>=gamepad_repeat[i]) {
            if (update_input_key(vk,KEY_GAMEPAD,true,true))
                gamepad_repeat[i]=now+(menu_pointer_enabled?32:95);
        }
    }
}

static void pump_messages(void) {
    SDL_Event event;
    if (!main_window) return;
    uint32_t game=active_exploration_game();
    if (game && camera_applied!=scene_generation && message_count<255) {
        camera_applied=scene_generation;
        /* F2 是切换键，已经处于该模式时不能再按一次。F4 会刷新新场景的起始视点。 */
        if (camera_mode==0x73 || (camera_mode==0x71 && MEM32(game+4)==0)) {
            enqueue_message(MAIN_HWND,0x100,camera_mode,1);
            enqueue_message(MAIN_HWND,0x101,camera_mode,0xc0000001);
            fprintf(stderr,"[镜头] 场景切换后恢复 F%u\n",camera_mode-0x6f);
        }
    }
    Uint32 id=SDL_GetWindowID(main_window);
    static bool clear_keyboard;
    for (;;) {
        /* 失焦时 Windows 可能不再送释放事件。队列满了就等 Guest 消费后继续释放。 */
        if (clear_keyboard) {
            for (uint32_t vk=0;vk<256 && message_count<256;vk++) {
                if (key_sources[vk]&(KEY_KEYBOARD|KEY_WASD))
                    update_input_key(vk,KEY_KEYBOARD|KEY_WASD,false,false);
            }
            if (message_count==256) break;
            clear_keyboard=false;
        }
        if (message_count==256 || !SDL_PollEvent(&event)) break;
        switch(event.type) {
            case SDL_EVENT_QUIT:
                enqueue_message(0,0x12,0,0); break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                if (event.window.windowID==id && desktop_boot_enabled) {
                    enqueue_message(MAIN_HWND,FY_INPUT_FOCUS_LOST,0,0);
                    clear_keyboard=true;
                    gamepad_ready=false;
                }
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if (event.window.windowID==id) enqueue_message(MAIN_HWND,0x10,0,0);
                break;
            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
                if (event.key.windowID!=id) break;
#ifdef _WIN32
                if (developer_mode_enabled && event.key.key==SDLK_F9) {
                    if (event.type==SDL_EVENT_KEY_DOWN && !event.key.repeat)
                        enqueue_message(MAIN_HWND,FY_DEV_MENU_MESSAGE,0,0);
                    break;
                }
#endif
                uint32_t alias=direction_alias(event.key.key);
                uint32_t vk=alias?alias:virtual_key(event.key.key);
                if (!vk) break;
                if (desktop_boot_enabled && vk==0x7a) {
                    if (event.type==SDL_EVENT_KEY_DOWN && !event.key.repeat)
                        fullscreen_requested=!fullscreen_requested;
                    break;
                }
                bool up=event.type==SDL_EVENT_KEY_UP;
                if (game && !up && (vk==0x71 || vk==0x73)) {
                    if (event.key.repeat) break;
                    camera_mode=(vk==0x71 && MEM32(game+4)==1)?0:vk;
                    camera_applied=scene_generation;
                    fprintf(stderr,"[镜头] 请求 F%u，记忆=%u\n",vk-0x6f,camera_mode);
                }
                update_input_key(vk,alias?KEY_WASD:KEY_KEYBOARD,!up,event.key.repeat);
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
                if (event.motion.windowID!=id) break;
                map_mouse(event.motion.x,event.motion.y);
                enqueue_message(MAIN_HWND,0x200,mouse_wparam(),mouse_lparam()); break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
                if (event.button.windowID!=id) break;
                unsigned mask=0,msg=0; bool up=event.type==SDL_EVENT_MOUSE_BUTTON_UP;
                switch(event.button.button) {
                    case SDL_BUTTON_LEFT: mask=1; msg=0x201; break;
                    case SDL_BUTTON_RIGHT: mask=2; msg=0x204; break;
                    case SDL_BUTTON_MIDDLE: mask=16; msg=0x207; break;
                    default: break;
                }
                if (!mask) break;
                if (!map_mouse(event.button.x,event.button.y) && !up) break;
                if (up && !(mouse_keys&mask)) break;
                fprintf(stderr,"[鼠标] %s %u,%u\n",up?"释放":"按下",mouse_x,mouse_y);
                if (up) mouse_keys&=~mask; else mouse_keys|=mask;
                if (enqueue_message(MAIN_HWND,msg+up,mouse_wparam(),mouse_lparam()) && event.button.timestamp)
                    messages[message_count-1].time=(Uint32)(event.button.timestamp/SDL_NS_PER_MS);
                break;
            }
            /* 无界面驱动会产生窗口事件；焦点等桌面语义尚未实现，不伪造激活消息。 */
            default: break;
        }
    }
    pump_gamepad((SDL_GetWindowFlags(main_window)&SDL_WINDOW_INPUT_FOCUS)!=0,game!=0);
    apply_fullscreen_request();
}

/* 显式回归入口：只有用户提供样本且指定环境变量时才模拟一次菜单点击。
 * 每次 Flip 只投递一个 SDL 事件，确保原版有机会分别处理移动、按下和释放。
 * 正常启动不生成任何输入；坐标来自实际 640×480 主菜单画面。 */
static bool menu_test_enabled;
void fy_menu_test_step(void) {
#if FY_SAMPLE_PROVIDED
    static unsigned step;
    if (!menu_test_enabled || !main_window || step>=3) return;
    SDL_Event e={0};
    if (step==0) {
        e.type=SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID=SDL_GetWindowID(main_window);
        e.motion.x=480; e.motion.y=220;
    } else {
        e.type=step==1?SDL_EVENT_MOUSE_BUTTON_DOWN:SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID=SDL_GetWindowID(main_window);
        e.button.button=SDL_BUTTON_LEFT;
        e.button.x=480; e.button.y=220;
        e.button.clicks=1;
    }
    if (!SDL_PushEvent(&e)) hle_fatal("菜单诊断事件投递失败：%s",SDL_GetError());
    fprintf(stderr,"[菜单输入诊断] SDL 事件步骤=%u 坐标=480,220\n",++step);
#endif
}

/* 原版 0042A877 循环在定时任务到期前持续轮询。
 * 只在同一消息泵反复查空时短暂休眠；已有消息直接交给游戏。 */
static unsigned empty_polls;
static void peek_message(void) {
    uint32_t ptr=A32(0), hwnd=A32(1), low=A32(2), high=A32(3), flags=A32(4);
    if (!ptr || (hwnd && hwnd!=MAIN_HWND && hwnd!=UINT32_MAX) || (flags&~1u)) {
        hle_set_last_error(87); RET(0,5);
    }
    pump_messages();
    for (unsigned i=0;i<message_count;i++) {
        FYMessage m=messages[i];
        /* WM_QUIT 不受范围过滤限制；-1 只匹配线程消息。 */
        if (m.msg!=0x12 && ((hwnd==UINT32_MAX && m.hwnd) ||
            (hwnd==MAIN_HWND && m.hwnd!=hwnd) || ((low||high)&&(m.msg<low||m.msg>high)))) continue;
        memcpy(hle_ptr(ptr),&m,sizeof(m));
        empty_polls=0;
        last_message=m;
        if (flags&1u) {
            /* GetKeyState 反映已取出的键盘消息，不提前暴露队列中尚未消费的释放事件。 */
            if ((m.msg==0x100 || m.msg==0x101) && m.w<256) key_down[m.w]=m.msg==0x100;
            memmove(messages+i,messages+i+1,(message_count-i-1)*sizeof(m));
            --message_count;
        }
        RET(1,5);
    }
    if (desktop_boot_enabled && !message_count && g_cur_func==0x00412A60 && ++empty_polls>=8) {
        empty_polls=0;
        SDL_Delay(1);
    }
    RET(0,5);
}
/* 原版界面对象使用 thiscall，通过宿主调用时显式设置并恢复 ECX。 */
static void battle_ui_call(uint32_t object,unsigned slot,int count,const uint32_t *args) {
    uint32_t saved=g_ecx;
    g_ecx=object;
    hle_call_guest(MEM32(MEM32(object)+slot),count,args);
    g_ecx=saved;
}

/* 战斗的方向键保留原版高亮和目标遍历，确认则沿用控件及战斗控制器的处理。 */
static bool battle_keyboard(FYMessage m) {
    if (!desktop_boot_enabled || (m.msg!=0x100 && m.msg!=0x101)) return false;
    uint32_t game=MEM32(0x004E7508), battle=MEM32(0x004E1A8C);
    if (!game || MEM32(game)!=1 || !battle || MEM32(battle)!=0x004C90E8) return false;
    bool confirm=m.w==0x0d || m.w==0x20;
    bool direction=m.w>=0x25 && m.w<=0x28;
    if (!confirm && !direction) return false;

    bool press=m.msg==0x100;
    if (!press) return confirm;
    uint32_t wheel=MEM32(battle+0x7a4), first_button=UINT32_MAX;
    uint32_t bank=0, button_count=0, buttons=0;
    if (wheel && MEM32(wheel)==0x004CA468 && !MEM32(wheel+0x0c) && !MEM32(wheel+0x1c) &&
        MEM32(wheel+0x20) && !MEM32(wheel+0x94)) {
        /* 道具和目标列表仍会显示轮盘底图。只有当前页存在可选按钮时才接管方向键。 */
        bank=MEM32(wheel+0xa8)*4;
        button_count=MEM32(wheel+0x8c);
        buttons=MEM32(wheel+0x98);
        for (uint32_t i=bank;buttons && i<button_count && i<bank+4;i++) {
            if ((int32_t)MEM32(buttons+i*4)<0) continue;
            first_button=i;
            break;
        }
    }
    enum { ITEM_LIST=0x3c, ITEM_TARGET=0x3e, SKILL_LIST=0x46, SKILL_TARGET=0x48, ATTACK_TARGET=0x50 };
    uint32_t phase=MEM32(battle+0x178);
    bool choosing_target=phase==ITEM_TARGET || phase==SKILL_TARGET || phase==ATTACK_TARGET;
    if (first_button!=UINT32_MAX && direction) {
        /* 原版方向键会同时选择并触发按钮。单独调用高亮方法，Enter 再触发原按钮。 */
        static const unsigned index_for_key[]={3,0,1,2};
        unsigned index=bank+index_for_key[m.w-0x25];
        if (index<button_count && (int32_t)MEM32(buttons+index*4)>=0) {
            uint32_t select[]={index,1};
            battle_ui_call(wheel,0x7c,2,select);
            MEM32(wheel+0x90)=1;
        }
        return true;
    }
    if (choosing_target && direction) {
        /* 目标只有一条选择顺序。上下也可以翻选，沿用原版阵营和在场判定。 */
        uint32_t input[]={m.w==0x25 || m.w==0x26?0x25:0x27,1};
        if ((int32_t)MEM32(battle+0x1dc)<0) input[0]=0x27;
        hle_call_guest(0x004764D0,2,input);
        return true;
    }
    if (confirm) {
        if (m.l&0x40000000u) return true;
        if (phase==ITEM_LIST || phase==SKILL_LIST) {
            /* 道具和招式列表用 0x1000 表示点击确定。沿用原版选择行及下一阶段检查。 */
            uint32_t list=MEM32(battle+(phase==ITEM_LIST?0x7a8:0x7ac));
            if (list && (int32_t)MEM32(list+0x6c0)>=0 && MEM32(battle+0x110)) {
                uint32_t chosen[]={0x1000,0,0,list};
                hle_call_guest(0x00456660,4,chosen);
            }
            return true;
        }
        if (first_button!=UINT32_MAX && (int32_t)MEM32(wheel+0x88)<0) {
            uint32_t select[]={first_button,1};
            battle_ui_call(wheel,0x7c,2,select);
        }
        if (choosing_target && (int32_t)MEM32(battle+0x1dc)<0) {
            uint32_t first[]={0x27,1};
            hle_call_guest(0x004764D0,2,first);
        }
        /* 原版 Win32 绑定漏了 Enter。这里把它交给原来的 GUI 和战斗按键分派器。 */
        uint32_t input[]={0x0d,1};
        hle_call_guest(0x004764D0,2,input);
        return true;
    }
    return false;
}

/* 菜单焦点跟随原版当前注册、可响应点击的按钮。坐标沿用原版精灵父子关系，
 * 因此弹窗按钮的相对位置、宽屏黑边和窗口缩放都不会改变命中点。 */
typedef struct { uint32_t button; int x,y; uint32_t group; } MenuPoint;
static MenuPoint menu_focus;

static void menu_mouse(uint32_t msg,unsigned mask,int x,int y) {
    mouse_x=x;
    mouse_y=y;
    window_message(msg,mouse_wparam()|mask,mouse_lparam());
}

static unsigned menu_button_point(uint32_t button,MenuPoint *point) {
    if (!button || MEM32(button)!=0x004C9928 || MEM32(button+0x0c) ||
        MEM32(button+0x1c)) return 0;

    /* +0x14 是精灵句柄。原版 0043CD00 从句柄取得当前精灵。 */
    uint32_t handle=MEM32(button+0x14);
    uint32_t sprite=hle_call_guest(0x0043CD00,1,&handle);
    if (!sprite) return 0;
    int x=(int32_t)MEM32(sprite+0x10)/2,y=(int32_t)MEM32(sprite+0x14)/2;
    for (unsigned depth=0;sprite && depth<16;depth++) {
        x+=(int32_t)MEM32(sprite+8);
        y+=(int32_t)MEM32(sprite+0x0c);
        sprite=MEM32(sprite+0x40);
    }
    if (sprite || x<0 || x>=logical_w || y<0 || y>=logical_h) return 0;
    *point=(MenuPoint){.button=button,.x=x,.y=y};
    return 1;
}

static void menu_click(MenuPoint point,unsigned button) {
    menu_mouse(0x200,0,point.x,point.y);
    menu_mouse(button==1?0x201:0x204,button,point.x,point.y);
    menu_mouse(button==1?0x202:0x205,0,point.x,point.y);
}

static bool menu_keyboard(FYMessage m) {
    if (!desktop_boot_enabled || (m.msg!=0x100 && m.msg!=0x101)) return false;
    bool tab=m.w==9, direction=m.w>=0x25 && m.w<=0x28, confirm=m.w==13 || m.w==32;
    bool cancel=m.w==0x1b;
    if (!tab && !direction && !confirm && !cancel) return false;
    uint32_t game=MEM32(0x004E7508),ui=MEM32(0x004E2B38);
    if (!game || MEM32(game)!=5 || !ui || MEM32(ui)!=0x004C9B70) return false;

    /* 从活动界面容器取按钮。系统标签和角色栏由 004C99C0 按钮组转发鼠标输入。 */
    MenuPoint points[200];
    unsigned count=0;
    uint32_t active_count=MEM32(ui+4), modal=MEM32(ui+0xfb4);
    uint32_t save_list=0,cancel_button=0;
    bool focus_attached=false;
    if (active_count>200 || modal) return false;
    for (unsigned i=0;i<active_count && count<SDL_arraysize(points);i++) {
        uint32_t control=MEM32(ui+8+4*i);
        if (!control) continue;
        if (control==menu_focus.button) focus_attached=true;
        if (MEM32(control+0x0c) || MEM32(control+0x1c)) continue;
        uint32_t type=MEM32(control);
        if (type==0x004C9CE8) save_list=control;
        if (type==0x004CA2B8) cancel_button=MEM32(control+0x17c);
        if (type==0x004C9928 && MEM32(control+0x38)==0x002DCBB2) cancel_button=control;
        if (type==0x004C99C0) {
            uint32_t group=MEM32(control+0x38);
            if (group && group==menu_focus.group) focus_attached=true;
            unsigned buttons=MEM32(control+0x1f8);
            for (unsigned j=0;j<buttons && j<100 && count<SDL_arraysize(points);j++) {
                uint32_t button=MEM32(control+0x68+j*4);
                if (button==menu_focus.button) focus_attached=true;
                if (menu_button_point(button,&points[count])) points[count++].group=group;
            }
        } else {
            count+=menu_button_point(control,&points[count]);
        }
    }
    if (!count) return false;

    int current=-1;
    for (unsigned i=0;i<count;i++) if (points[i].button==menu_focus.button) current=(int)i;
    if (m.msg==0x101) return true;
    if ((tab || confirm || cancel) && (m.l&0x40000000u)) return true;
    if (cancel) {
        MenuPoint point;
        menu_focus=(MenuPoint){0};
        if (save_list && !cancel_button) cancel_button=MEM32(save_list+0x818);
        if (menu_button_point(cancel_button,&point)) menu_click(point,1);
        else menu_click((MenuPoint){.x=(int)mouse_x,.y=(int)mouse_y},2);
        return true;
    }
    /* 存读档列表默认沿用自己的行号、翻页和确认按钮。Tab 可移到列表外的按钮。 */
    if (save_list && current<0 && !tab) {
        if (direction) {
            uint32_t saved_ecx=g_ecx,args[]={m.w,1};
            g_ecx=save_list;
            hle_call_guest(0x004751C0,2,args);
            g_ecx=saved_ecx;
        } else {
            /* 游戏内列表另有储存按钮，标题读档列表只注册载入按钮。 */
            uint32_t button=MEM32(save_list+0x810);
            if (!button) button=MEM32(save_list+0x814);
            MenuPoint point;
            if (menu_button_point(button,&point)) menu_click(point,1);
        }
        return true;
    }

    int best=0;
    if (direction && focus_attached) {
        best=current;
        int best_score=INT_MAX;
        for (unsigned i=0;i<count;i++) {
            int dx=points[i].x-menu_focus.x,dy=points[i].y-menu_focus.y;
            int ahead=m.w==0x25?-dx:m.w==0x26?-dy:m.w==0x27?dx:dy;
            int across=m.w==0x25 || m.w==0x27?dy:dx;
            int score=ahead+2*abs(across);
            if (ahead>0 && score<best_score) {
                best=(int)i;
                best_score=score;
            }
        }
        /* 当前标签激活后可能变为禁用，仍可从其位置向下一个标签移动。 */
        if (best<0) return true;
    } else if (current<0) {
        for (unsigned i=1;i<count;i++) {
            if (points[i].y<points[best].y ||
                (points[i].y==points[best].y && points[i].x<points[best].x)) best=(int)i;
        }
    } else if (tab) {
        int step=key_down[0x10]?-1:1;
        best=(current+step+(int)count)%(int)count;
        if (save_list && (current+step<0 || current+step>=(int)count)) {
            menu_focus=(MenuPoint){0};
            return true;
        }
    } else {
        best=current;
    }

    MenuPoint point=points[best];
    menu_focus=point;
    /* 先显示焦点，按确认时才交给原版按钮。原版仍负责检查并执行相应菜单动作。 */
    if (confirm && current>=0) menu_click(point,1);
    else menu_mouse(0x200,0,point.x,point.y);
    return true;
}

/* 有些原版控件需要拖动或精确点选。键盘光标保留游戏内的鼠标语义，
 * 使用逻辑坐标，不移动桌面指针，也不影响下一次实体鼠标输入。 */
static uint32_t menu_pointer_button, menu_pointer_key_held;
static int menu_pointer_x,menu_pointer_y;

static bool menu_pointer_key(FYMessage m) {
    if (!desktop_boot_enabled || (m.msg!=0x100 && m.msg!=0x101)) return false;
    bool press=m.msg==0x100, repeat=(m.l&0x40000000u)!=0;
    if (m.w==0x77) {
        if (press && !repeat && !menu_pointer_button) {
            menu_pointer_enabled=!menu_pointer_enabled;
            if (menu_pointer_enabled) {
                menu_pointer_x=mouse_x<(uint32_t)logical_w?(int)mouse_x:logical_w/2;
                menu_pointer_y=mouse_y<(uint32_t)logical_h?(int)mouse_y:logical_h/2;
                menu_mouse(0x200,0,menu_pointer_x,menu_pointer_y);
            }
        }
        return true;
    }
    if (!menu_pointer_enabled) return false;
    if (m.w>=0x25 && m.w<=0x28) {
        if (press) {
            int step=key_down[0x10]?2:10;
            menu_pointer_x=SDL_clamp(menu_pointer_x+step*((m.w==0x27)-(m.w==0x25)),0,logical_w-1);
            menu_pointer_y=SDL_clamp(menu_pointer_y+step*((m.w==0x28)-(m.w==0x26)),0,logical_h-1);
            menu_mouse(0x200,menu_pointer_button,menu_pointer_x,menu_pointer_y);
        }
        return true;
    }

    /* 保持按下和释放分离，让滑块与拖动操作收到原来的顺序。 */
    unsigned mask=m.w==13 || m.w==32?1:m.w==8 || m.w==0x1b?2:0;
    if (!mask) return false;
    if (press && !repeat && !menu_pointer_button) {
        menu_pointer_button=mask;
        menu_pointer_key_held=m.w;
        menu_mouse(mask==1?0x201:0x204,mask,menu_pointer_x,menu_pointer_y);
    } else if (!press && menu_pointer_button && menu_pointer_key_held==m.w) {
        menu_pointer_button=0;
        menu_pointer_key_held=0;
        menu_mouse(mask==1?0x202:0x205,0,menu_pointer_x,menu_pointer_y);
    }
    return true;
}

static void dispatch_message(void) {
    if (!A32(0)) RET(0,1);
    FYMessage m; memcpy(&m,APTR(0),sizeof(m));
    if (m.msg==0x12 || !m.hwnd) RET(0,1);
    if (!main_window || m.hwnd!=MAIN_HWND) RET(0,1);
#ifdef _WIN32
    if (m.msg==FY_DEV_MENU_MESSAGE) {
        if (developer_mode_enabled) open_developer_menu();
        RET(0,1);
    }
#endif
    if (m.msg==FY_INPUT_FOCUS_LOST) {
        /* 失焦时终止拖动。在画面外释放，避免把拖动误提交为点击。 */
        if (menu_pointer_button)
            menu_mouse(menu_pointer_button==1?0x202:0x205,0,-1,-1);
        menu_pointer_button=menu_pointer_key_held=0;
        RET(0,1);
    }
    if (m.msg>=0x200 && m.msg<=0x209) menu_focus=(MenuPoint){0};
    if (menu_pointer_key(m) || battle_keyboard(m) || menu_keyboard(m)) RET(0,1);
    /* 单独记录点击的同步处理时间，区分输入消息排队与游戏回调长时间阻塞。 */
    if (desktop_boot_enabled && (m.msg==0x201 || m.msg==0x202)) {
        Uint32 start=(Uint32)SDL_GetTicks();
        uint32_t result=window_message(m.msg,m.w,m.l);
        Uint32 elapsed=(Uint32)SDL_GetTicks()-start, queued=start-m.time;
        if (elapsed>33 || queued>33)
            fprintf(stderr,"[点击耗时] msg=%03X 排队=%ums 回调=%ums\n",m.msg,queued,elapsed);
        RET(result,1);
    }
    if (desktop_boot_enabled && m.msg==0x100 && (m.w==0x71 || m.w==0x73))
        keyboard_camera_aim_valid=false;
    RET(window_message(m.msg,m.w,m.l),1);
}
/* 暂不生成 WM_CHAR：SDL 文本输入、CP950 双字节及 IME 需要单独的文字输入适配。
 * 原版普通按键消息仍按原样分派，不能虚报已经完成字符翻译。 */
static void translate_message(void) { RET(0,1); }
static void post_message(void) {
    if (A32(0)!=0 && (!main_window || A32(0)!=MAIN_HWND)) { hle_set_last_error(1400); RET(0,4); }
    if (!enqueue_message(A32(0),A32(1),A32(2),A32(3))) { hle_set_last_error(1816); RET(0,4); }
    RET(1,4);
}
static void post_quit(void) {
    if (!enqueue_message(0,0x12,A32(0),0)) hle_fatal("消息队列已满，无法提交 WM_QUIT");
    RET(0,1);
}
/* 复用 pcrecomp user32.c 的 wsprintfA 适配：Guest 可变参数从32位栈读取，
 * 不能将其转为宿主 va_list。Windows 此接口为 cdecl，参数由调用方清理。
 * 上游格式化器和 API 的1024字节限制保持不变。 */
static void format_ansi(void) {
    if (!A32(0) || !A32(1)) hle_fatal("wsprintfA 空指针");
    int n=hle_guest_format(ASTR(0),1024,ASTR(1),g_esp+12);
    RET((uint32_t)n,0);
}
static void get_message_time(void) { RET(last_message.time,0); }
static void get_message_pos(void) { RET((last_message.x&0xffffu)|((last_message.y&0xffffu)<<16),0); }
static void get_key_state(void) {
    uint32_t vk=A32(0); RET(vk<256 && key_down[vk]?0xffff8000u:0,1);
}
/* 用 SDL_PushEvent 输入真实 SDL 队列，仅在 map 自检运行。
 * 哨兵确保 VC6 MSG 的 28 字节以外不被修改。 */
static int message_probe(void) {
    message_count=0; SDL_FlushEvents(SDL_EVENT_FIRST,SDL_EVENT_LAST);
    uint32_t mark=hle_scratch_mark(), buf=hle_scratch(32), args[]={buf,0,0,0,0};
    memset(hle_ptr(buf),0x5a,32);
    SDL_Event e={0}; e.type=SDL_EVENT_KEY_DOWN; e.key.windowID=SDL_GetWindowID(main_window); e.key.key=SDLK_LEFT;
    int ok=SDL_PushEvent(&e);
    uint32_t peek=hle_resolve("PeekMessageA");
    ok &= hle_call_guest(peek,5,args)==1 && MEM32(buf+4)==0x100 && MEM32(buf+8)==0x25 && MEM32(buf+28)==0x5a5a5a5a;
    args[4]=1;
    ok &= hle_call_guest(peek,5,args)==1 && hle_call_guest(peek,5,args)==0;
    uint32_t key=0x25;
    ok &= (hle_call_guest(hle_resolve("GetKeyState"),1,&key)&0x8000)!=0;
    e.type=SDL_EVENT_KEY_UP; ok &= SDL_PushEvent(&e);
    ok &= hle_call_guest(peek,5,args)==1 && MEM32(buf+4)==0x101 && MEM32(buf+12)==0xc0000001;
    ok &= hle_call_guest(hle_resolve("GetKeyState"),1,&key)==0;
    /* W、实体上键与手柄共用 Guest 上键，先松开键盘不会停止手柄输入。 */
    e.key.key=SDLK_W; e.type=SDL_EVENT_KEY_DOWN;
    ok &= SDL_PushEvent(&e) && hle_call_guest(peek,5,args)==1 && MEM32(buf+8)==0x26;
    e.key.key=SDLK_UP;
    ok &= SDL_PushEvent(&e) && hle_call_guest(peek,5,args)==0;
    ok &= update_input_key(0x26,KEY_GAMEPAD,true,false) && hle_call_guest(peek,5,args)==0;
    e.type=SDL_EVENT_KEY_UP;
    ok &= SDL_PushEvent(&e) && hle_call_guest(peek,5,args)==0;
    e.key.key=SDLK_W;
    ok &= SDL_PushEvent(&e) && hle_call_guest(peek,5,args)==0;
    key=0x26;
    ok &= (hle_call_guest(hle_resolve("GetKeyState"),1,&key)&0x8000)!=0;
    ok &= update_input_key(key,KEY_GAMEPAD,false,false);
    ok &= hle_call_guest(peek,5,args)==1 && MEM32(buf+4)==0x101 && MEM32(buf+8)==key;
    ok &= hle_call_guest(hle_resolve("GetKeyState"),1,&key)==0;
    memset(&e,0,sizeof(e)); e.type=SDL_EVENT_MOUSE_BUTTON_DOWN; e.button.windowID=SDL_GetWindowID(main_window);
    e.button.button=SDL_BUTTON_LEFT; e.button.x=23; e.button.y=45;
    ok &= SDL_PushEvent(&e);
    args[2]=args[3]=0x200; ok &= hle_call_guest(peek,5,args)==0;
    args[2]=args[3]=0; ok &= hle_call_guest(peek,5,args)==1 && MEM32(buf+4)==0x201 && MEM32(buf+8)==1 && MEM32(buf+12)==(23u|(45u<<16));
    uint32_t exit_code=17; hle_call_guest(hle_resolve("PostQuitMessage"),1,&exit_code);
    args[2]=args[3]=0x100; ok &= hle_call_guest(peek,5,args)==1 && MEM32(buf+4)==0x12 && MEM32(buf+8)==17;
    ok &= hle_call_guest(hle_resolve("DispatchMessageA"),1,&buf)==0;
    /* 经 PostMessage 投递 WM_PAINT，再使用原版窗口过程验证真实分派。 */
    uint32_t posted[]={MAIN_HWND,0x0f,0,0};
    paint_pending=1;
    ok &= hle_call_guest(hle_resolve("PostMessageA"),4,posted)==1;
    args[2]=args[3]=0;
    ok &= hle_call_guest(peek,5,args)==1 && MEM32(buf+4)==0x0f;
    hle_call_guest(hle_resolve("DispatchMessageA"),1,&buf);
    ok &= !paint_pending && !paint_active;
    ok &= MEM32(buf+28)==0x5a5a5a5a;
    /* 验证上游 Guest 可变参数解释器：字符串指针、整数以及结束符。 */
    uint32_t fmt=hle_scratch_copy("%s-%04X",8), word=hle_scratch_copy("test",5), dest=hle_scratch(1024);
    uint32_t format_args[]={dest,fmt,word,42};
    ok &= hle_call_guest(hle_resolve("wsprintfA"),4,format_args)==9 && !strcmp(hle_ptr(dest),"test-002A");
    /* 捕获是单窗口逻辑状态，验证旧归属、重复捕获、释放通知及无效 HWND。 */
    uint32_t captured=MAIN_HWND, invalid=1;
    ok &= hle_call_guest(hle_resolve("SetCapture"),1,&invalid)==0;
    ok &= hle_call_guest(hle_resolve("SetCapture"),1,&captured)==0;
    ok &= hle_call_guest(hle_resolve("GetCapture"),0,NULL)==MAIN_HWND;
    ok &= hle_call_guest(hle_resolve("SetCapture"),1,&captured)==MAIN_HWND;
    ok &= hle_call_guest(hle_resolve("ReleaseCapture"),0,NULL)==1;
    ok &= hle_call_guest(hle_resolve("GetCapture"),0,NULL)==0;
    ok &= hle_call_guest(hle_resolve("ReleaseCapture"),0,NULL)==0;
    fprintf(stderr,"[鼠标捕获 ABI] 单窗口归属及释放：%s\n",ok?"通过":"失败");
    mouse_keys=mouse_x=mouse_y=0; memset(key_down,0,sizeof(key_down)); memset(key_sources,0,sizeof(key_sources)); memset(&last_message,0,sizeof(last_message));
    hle_scratch_release(mark);
    fprintf(stderr,"[MSG32 ABI] SDL 键鼠事件、过滤、移除、退出消息及边界：%s\n",ok?"通过":"失败");
    return !ok;
}

static const win32hle_shim strict_shims[] = {
    {"SetCapture",set_capture},{"GetCapture",get_capture},{"ReleaseCapture",release_capture},
    {"PeekMessageA",peek_message},{"DispatchMessageA",dispatch_message},{"TranslateMessage",translate_message},
    {"PostMessageA",post_message},{"PostQuitMessage",post_quit},{"GetMessageTime",get_message_time},
    {"GetMessagePos",get_message_pos},{"GetKeyState",get_key_state},{"wsprintfA",format_ansi},
    {"MessageBeep",message_beep},
    {"SetRectEmpty",set_rect_empty},{"SetRect",set_rect},
    {"RtlUnwind", unwind}, {"RegisterWindowMessageA", register_message},
    {"GetSystemMetrics", get_system_metrics}, {"GetDC", get_dc},
    {"GetDeviceCaps", get_device_caps}, {"ReleaseDC", release_dc},
    {"GetSysColor", get_sys_color}, {"GetSysColorBrush", get_sys_color_brush},
    {"ShowCursor",show_cursor},{"LoadCursorA", load_cursor}, {"LoadIconA", load_icon},{"LoadBitmapA",load_bitmap},
    {"CreateSolidBrush",create_brush},{"DeleteObject",delete_object},
    {"RegisterClassExA",register_class},{"UnregisterClassA",unregister_class},{"FindWindowA",find_window},
    {"UpdateWindow",update_window},{"BeginPaint",begin_paint},{"EndPaint",end_paint},{"GetClientRect",get_client_rect},
    {"CreateWindowExA",create_window},{"DefWindowProcA",default_window_proc},{"DestroyWindow",destroy_window},{"ShowWindow",show_window},{0,0}
};
/* 导入的合成地址只是分派编号，不是可执行的x86跳板。 */
static uint32_t bind_import(const char *name) {
    uint32_t va = hle_resolve(name);
    if (va) ++known;
    else { ++missing; va = hle_resolve_or_stub(name); }
    return va;
}
/* 通过真实 HLE 分派测试 Guest 字节、UTF-16 长度、错误码及双字节边界。
 * 数据为自造的公开字符样本，不复制游戏对话；每次 map 独立进程执行。 */
static int com_probe(void) {
    uint8_t *buf=hle_alloc(40); uint32_t b=hle_va(buf);
    memset(buf,0x5a,40);
    uint32_t zero=0, args[]={b,0,1,b+16,b+32};
    int ok=hle_call_guest(hle_resolve("CoInitialize"),1,&zero)==0;
    ok &= hle_call_guest(hle_resolve("CoCreateInstance"),5,args)==0x80040154u && !MEM32(b+32);
    hle_call_guest(hle_resolve("CoUninitialize"),0,NULL);
    hle_free(buf); fprintf(stderr,"[COM ABI] 未注册类正确拒绝=%s\n",ok?"通过":"失败"); return !ok;
}
static int locale_probe(void) {
    uint32_t acp=hle_call_guest(hle_resolve("GetACP"),0,NULL);
    uint32_t oem=hle_call_guest(hle_resolve("GetOEMCP"),0,NULL);
    uint8_t *buf=hle_alloc(128);
    if (!buf) return 1;
    memset(buf,0xcc,128);
    uint32_t base=hle_va(buf), ci[]={0,base};
    int ok=acp==950 && oem==950 && hle_call_guest(hle_resolve("GetCPInfo"),2,ci)==1 && buf[0]==2 && buf[6]==0x81 && buf[7]==0xfe;
    const uint8_t raw[]={0x41,0xf9,0xd7,0xf9,0xd8,0}; /* ASCII、两个 CP950 扩展字及 NUL */
    const uint8_t wide[]={0x41,0,0xb9,0x92,0xcf,0x88,0,0};
    memcpy(buf+24,raw,sizeof(raw));
    uint32_t mb[]={0,8,base+24,UINT32_MAX,0,0};
    uint32_t n=hle_call_guest(hle_resolve("MultiByteToWideChar"),6,mb);
    mb[4]=base+48; mb[5]=3;
    ok &= n==4 && hle_call_guest(hle_resolve("MultiByteToWideChar"),6,mb)==0 && hle_get_last_error()==122 && buf[48]==0xcc;
    mb[5]=4;
    ok &= hle_call_guest(hle_resolve("MultiByteToWideChar"),6,mb)==4 && !memcmp(buf+48,wide,sizeof(wide)) && buf[56]==0xcc;
    uint32_t rev[]={950,0x400,base+48,UINT32_MAX,base+64,6,0,base+80};
    ok &= hle_call_guest(hle_resolve("WideCharToMultiByte"),8,rev)==6 && !memcmp(buf+64,raw,sizeof(raw)) && !MEM32(base+80) && buf[70]==0xcc;
    /* U+00A5 在 Python CP950 中映射为全角日元符号，禁止最佳匹配时须报告替代。 */
    buf[48]=0xa5; buf[49]=0;
    rev[3]=1; rev[5]=6;
    ok &= hle_call_guest(hle_resolve("WideCharToMultiByte"),8,rev)==1 && buf[64]=='?' && MEM32(base+80)==1;
    buf[24]=0xff; mb[3]=1; mb[5]=4;
    ok &= hle_call_guest(hle_resolve("MultiByteToWideChar"),6,mb)==0 && hle_get_last_error()==1113;
    mb[1]=0; ok &= hle_call_guest(hle_resolve("MultiByteToWideChar"),6,mb)==1 && buf[48]==0xfd && buf[49]==0xff;
    fprintf(stderr,"[Guest CP950] ACP=%u OEM=%u 双向/长度/错误/替代=%s\n",acp,oem,ok?"通过":"失败");
    hle_free(buf);
    return !ok;
}
/* 用实际分派验证画刷、窗口类及 SDL dummy 窗口生命周期；不产生可见画面。 */
static int class_probe(void) {
    uint32_t c=0x123456, b=hle_call_guest(hle_resolve("CreateSolidBrush"),1,&c);
    uint32_t *wc=hle_alloc(48);
    if (!wc) return 1;
    memset(wc,0,48); wc[0]=48; wc[2]=0x00411590; wc[5]=0x400000; wc[8]=b; wc[10]=hle_guest_strdup("FongYungProbe.Window");
    uint32_t v=hle_va(wc), atom=hle_call_guest(hle_resolve("RegisterClassExA"),1,&v);
    uint32_t duplicate=hle_call_guest(hle_resolve("RegisterClassExA"),1,&v);
    uint32_t args[]={atom,0x400000};
    int ok=b && atom && !duplicate && hle_get_last_error()==1410;
    /* 实际创建 SDL 对象，并验证原始双字节标题在宿主中成为 UTF-8。 */
    uint32_t title=hle_guest_strdup("\xf9\xd7\xf9\xd8");
    uint32_t create_args[]={0,atom,title,0,0,0,640,480,0,0,0x400000,0};
    uint32_t hwnd=hle_call_guest(hle_resolve("CreateWindowExA"),12,create_args);
    ok &= hwnd==MAIN_HWND && main_window && !strcmp(SDL_GetWindowTitle(main_window),"\xe9\x8a\xb9\xe8\xa3\x8f");
    ok &= hle_call_guest(hle_resolve("UnregisterClassA"),2,args)==0 && hle_get_last_error()==1412;
    uint32_t show_args[]={hwnd,1};
    ok &= hle_call_guest(hle_resolve("ShowWindow"),2,show_args)==0;
    /* 验证更新区只分派一次；真实启动则进入游戏对象的绘制分支。 */
    unsigned previous=paint_dispatches;
    ok &= hle_call_guest(hle_resolve("UpdateWindow"),1,&hwnd)==1;
    ok &= hle_call_guest(hle_resolve("UpdateWindow"),1,&hwnd)==1 && paint_dispatches==previous+1;
    uint32_t mark=hle_scratch_mark(), rect=hle_scratch(20), ps=hle_scratch(68);
    uint32_t ca[]={hwnd,rect}, pa[]={hwnd,ps};
    MEM32(rect+16)=MEM32(ps+64)=0x12345678;
    ok &= hle_call_guest(hle_resolve("GetClientRect"),2,ca)==1 && MEM32(rect+8)==640 && MEM32(rect+12)==480 && MEM32(rect+16)==0x12345678;
    paint_pending=1;
    ok &= hle_call_guest(hle_resolve("BeginPaint"),2,pa)==PAINT_DC && MEM32(ps+16)==640 && MEM32(ps+20)==480 && MEM32(ps+64)==0x12345678;
    ok &= hle_call_guest(hle_resolve("EndPaint"),2,pa)==1 && !paint_active && !paint_pending;
    hle_scratch_release(mark);
    /* 显示计数跨越零时才改变 SDL 光标状态，最后恢复初始计数。 */
    uint32_t hide=0, show=1;
    ok &= hle_call_guest(hle_resolve("ShowCursor"),1,&hide)==UINT32_MAX;
    ok &= hle_call_guest(hle_resolve("ShowCursor"),1,&hide)==UINT32_MAX-1;
    ok &= hle_call_guest(hle_resolve("ShowCursor"),1,&show)==UINT32_MAX;
    ok &= hle_call_guest(hle_resolve("ShowCursor"),1,&show)==0;
    uint32_t bitmap_args[]={0x400000,1};
    ok &= hle_call_guest(hle_resolve("LoadBitmapA"),2,bitmap_args)==0 && hle_get_last_error()==1814;
    ok &= fy_ddraw_window_test(hwnd)==0;
    ok &= message_probe()==0;
    fprintf(stderr,"[窗口更新区及 PAINTSTRUCT32] %s\n",ok?"通过":"失败");
    show_args[1]=0;
    ok &= hle_call_guest(hle_resolve("ShowWindow"),2,show_args)==1;
    ok &= hle_call_guest(hle_resolve("DestroyWindow"),1,&hwnd)==1 && !main_window;
    hle_free(hle_ptr(title));
    fprintf(stderr,"[SDL3 窗口生命周期与 UTF-8 标题] %s\n",ok?"通过":"失败");
    ok &= hle_call_guest(hle_resolve("UnregisterClassA"),2,args)==1;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&b)==1;
    ok &= hle_call_guest(hle_resolve("DeleteObject"),1,&b)==0;
    fprintf(stderr,"[画刷与窗口类生命周期] %s\n",ok?"通过":"失败");
    hle_free(hle_ptr(wc[10])); hle_free(wc);
    return !ok;
}
/* 运行真实生成的叉积函数；检查高位宿主地址映射和 Guest 内存写回。 */
static int math_probe(void) {
    float *v = hle_alloc(9 * sizeof(float));
    if (!v) return 1;
    v[0]=1; v[1]=2; v[2]=3; v[3]=4; v[4]=5; v[5]=6;
    uint32_t a[] = {hle_va(v+6), hle_va(v), hle_va(v+3)};
    hle_call_guest(0x0040FFE0u, 3, a);
    fprintf(stderr,"[叉积] %.1f %.1f %.1f\n",v[6],v[7],v[8]);
    int ok = v[6]==-3 && v[7]==6 && v[8]==-3;
    hle_free(v);
    /* 原版场景使用 0x4106A0 求摄像机矩阵的逆。
     * 用含旋转、非均匀缩放及平移的矩阵验证原版重编译结果，而不是只验证宿主矩阵乘法。 */
    float *mat=hle_alloc(32*sizeof(float));
    if(!mat) return 1;
    const float input[16]={0,2,0,0,-3,0,0,0,0,0,4,0,10,20,30,1};
    memcpy(mat,input,64);
    memset(mat+16,0,64);
    uint32_t inv_args[]={hle_va(mat),hle_va(mat+16)};
    hle_call_guest(0x004106A0u,2,inv_args);
    float max_error=0;
    for(unsigned i=0;i<4;i++) for(unsigned j=0;j<4;j++) {
        float value=0;
        for(unsigned k=0;k<4;k++) value+=mat[4*i+k]*mat[16+4*k+j];
        float error=fabsf(value-(i==j?1.0f:0.0f));
        if(!isfinite(error)) error=INFINITY;
        if(error>max_error) max_error=error;
    }
    fprintf(stderr,"[Guest 矩阵求逆] A*A^-1 最大误差=%g\n",max_error);
    for(unsigned i=0;i<4;i++) fprintf(stderr,"[Guest 逆矩阵] %g %g %g %g\n",
        mat[16+4*i],mat[17+4*i],mat[18+4*i],mat[19+4*i]);
    hle_free(mat);
    return !ok || max_error>0.0001f;
}
int main(int argc, char **argv) {
#ifdef _WIN32
    /* 普通启动和开发模式共用实际游戏目录，其他参数继续用于隔离测试。 */
    char *desktop_args[]={argv[0],"--desktop-boot","-",NULL};
    developer_mode_enabled=argc==2 && !strcmp(argv[1],"--dev");
    if (argc==1 || developer_mode_enabled) {
        extern int fy_windows_start(void);
        if (!fy_windows_start()) return 64;
        extern bool fy_draw_trace;
        fy_draw_trace=false;
        argv=desktop_args;
        argc=3;
    }
#endif
    if (argc != 3 || (strcmp(argv[1],"--map") && strcmp(argv[1],"--boot") && strcmp(argv[1],"--gpu-boot") && strcmp(argv[1],"--gpu-map") && strcmp(argv[1],"--gpu-pad-boot") && strcmp(argv[1],"--desktop-boot"))) {
#ifdef _WIN32
        fprintf(stderr,"桌面启动：FongYungRecomp.exe [--dev]\n");
#endif
        fprintf(stderr,"用法：boot_probe --map/--boot/--gpu-boot/--gpu-map/--gpu-pad-boot/--desktop-boot 原版EXE\n"); return 64;
    }
    /* SDL3 提供实际的无界面窗口对象；仅显式 GPU 实验尝试创建真实设备。 */
    desktop_boot_enabled=!strcmp(argv[1],"--desktop-boot");
    /* 离屏自检使用静音设备。桌面运行交给 SDL 选择系统默认音频输出。 */
    if (!desktop_boot_enabled && !SDL_GetHint(SDL_HINT_AUDIO_DRIVER))
        SDL_SetHint(SDL_HINT_AUDIO_DRIVER,"dummy");
    fy_gpu_boot_enabled=desktop_boot_enabled || !strcmp(argv[1],"--gpu-boot") || !strcmp(argv[1],"--gpu-map") || !strcmp(argv[1],"--gpu-pad-boot");
    /* 自动菜单回归必须显式启用，并且只能用于用户样本的 GPU 启动模式。 */
    const char *menu_setting=getenv("FY_TEST_MENU_CLICK");
    menu_test_enabled=FY_SAMPLE_PROVIDED && !strcmp(argv[1],"--gpu-boot") && menu_setting && !strcmp(menu_setting,"1");
    hle_mem_init();
    win32hle_register(strict_shims);
    win32hle_register(fy_locale_shims);
    win32hle_register(fy_font_shims);
    extern const win32hle_shim fy_bitmap_shims[];
    win32hle_register(fy_bitmap_shims);
    fy_ddraw_probe_init();
    /* 复用固定上游 DirectSound 混音模块及 COM 类注册与分派机制。
     * 未注册的多媒体类由上游返回 REGDB_E_CLASSNOTREG，不伪造视频对象。 */
    win32hle_register(win32hle_dsound);
    win32hle_register(win32hle_ole32);
    extern const win32hle_shim fy_gamepad_shims[];
    win32hle_register(fy_gamepad_shims);
    extern const win32hle_shim fy_ifc_mouse_shims[];
    win32hle_register(fy_ifc_mouse_shims);
    extern const win32hle_shim fy_mixer_shims[];
    win32hle_register(fy_mixer_shims);
    /* 只登记游戏实际需要的只读 MMIO 子集，避免启用上游静音设备。 */
    extern const win32hle_shim fy_mmio_shims[];
    win32hle_register(fy_mmio_shims);
    win32hle_register(win32hle_kernel32);
    win32hle_register(win32hle_kernel32_crt);
    win32hle_register(win32hle_kernel32_ext);
    win32hle_register(win32hle_module);
    recomp_trap_hook = trap;
    /* 长时间诊断时可关闭逐次 HLE 跟踪，避免高频消息和计时查询产生大量日志。
     * 各模块自身的里程碑、错误及 GPU 诊断仍然保留。 */
    const char *asset_setting=getenv("FY_TRACE_ASSETS");
    trace_assets=asset_setting && !strcmp(asset_setting,"1");
    const char *trace_setting=getenv("FY_HLE_TRACE");
    win32hle_trace = !trace_setting || strcmp(trace_setting,"0");
    pe_image img;
    /* 双击运行时只还原静态数据。带参数的探针仍可用原始映像作对照。 */
#ifdef _WIN32
    extern int fy_init_data(pe_image *img);
    int failed=!strcmp(argv[2],"-")?fy_init_data(&img):recomp_pe_map(argv[2],&img);
#else
    int failed=recomp_pe_map(argv[2],&img);
#endif
    if (failed || img.base != 0x400000 || img.entry != 0x4B4461 || img.span != 0x100000) return 65;
    /* Guest 模块名须与本次构建选择的已校验样本一致，不能依赖宿主路径。 */
#if FY_SAMPLE_PROVIDED
    const char *guest_exe="C:\\FongYung.exe";
#else
    const char *guest_exe="C:\\FongYung.org.exe";
#endif
    hle_module_add(guest_exe, img.base, img.resource_rva, img.resource_size, 1);
    hle_set_command_line(guest_exe);
    /* 只在独立空工作目录启动探针，不把原版资产目录设为可写目录。 */
    hle_set_drive('C', ".");
    if (recomp_pe_bind(&img, bind_import) || known+missing != 292) return 66;
    fprintf(stderr,"[映射] Host基址=%p 已登记导入=%u 缺失导入=%u\n",(void*)g_mem_base,known,missing);
    if (!strcmp(argv[1],"--map") || !strcmp(argv[1],"--gpu-map")) {
        if (math_probe() || locale_probe() || class_probe() || fy_ddraw_probe_test() || fy_font_probe_test() || fy_bitmap_test() || fy_mci_test() || fy_mmio_test() || fy_audio_test() || fy_gamepad_test() || fy_ifc_mouse_test() || rect_probe() || com_probe()) return 67;
        /* 单独进程验证注册相同名称不分配新编号，不污染正式启动探针的消息表。 */
        uint32_t a = hle_guest_strdup("FongYungProbe.A"), b = hle_guest_strdup("FongYungProbe.B");
        uint32_t msg = hle_resolve("RegisterWindowMessageA");
        uint32_t x = hle_call_guest(msg,1,&a), y = hle_call_guest(msg,1,&b), z = hle_call_guest(msg,1,&a);
        fprintf(stderr,"[窗口消息] %04X %04X %04X\n",x,y,z);
        if (!(x == 0xC000 && y == 0xC001 && z == x)) return 1;
        uint32_t metric = 11, zero = 0;
        uint32_t icon = hle_call_guest(hle_resolve("GetSystemMetrics"),1,&metric);
        uint32_t dc = hle_call_guest(hle_resolve("GetDC"),1,&zero);
        uint32_t cap[] = {dc,88}, release[] = {0,dc};
        uint32_t dpi = hle_call_guest(hle_resolve("GetDeviceCaps"),2,cap);
        uint32_t ok = hle_call_guest(hle_resolve("ReleaseDC"),2,release);
        uint32_t again = hle_call_guest(hle_resolve("ReleaseDC"),2,release);
        fprintf(stderr,"[虚拟显示] icon=%u DPI=%u release=%u repeat=%u\n",icon,dpi,ok,again);
        if (!(icon == 32 && dpi == 96 && ok == 1 && again == 0 && !desktop_dc_refs)) return 1;
        uint32_t color_index=15;
        uint32_t color = hle_call_guest(hle_resolve("GetSysColor"),1,&color_index);
        uint32_t brush = hle_call_guest(hle_resolve("GetSysColorBrush"),1,&color_index);
        uint32_t brush2 = hle_call_guest(hle_resolve("GetSysColorBrush"),1,&color_index);
        fprintf(stderr,"[虚拟主题] COLORREF=%06X brush=%08X repeat=%08X\n",color,brush,brush2);
        if (!(color == 0xC0C0C0 && brush == 0x0DC1000F && brush == brush2)) return 1;
        uint32_t cursor_a[]={0,32512}, cursor_b[]={0,32514};
        uint32_t ca=hle_call_guest(hle_resolve("LoadCursorA"),2,cursor_a);
        uint32_t cb=hle_call_guest(hle_resolve("LoadCursorA"),2,cursor_b);
        uint32_t ca2=hle_call_guest(hle_resolve("LoadCursorA"),2,cursor_a);
        fprintf(stderr,"[系统光标标识] %08X %08X %08X\n",ca,cb,ca2);
        uint32_t icon_args[]={0x400000u,101};
        uint32_t icon_handle=hle_call_guest(hle_resolve("LoadIconA"),2,icon_args);
        uint32_t icon_again=hle_call_guest(hle_resolve("LoadIconA"),2,icon_args);
        icon_args[1]=999;
        uint32_t absent=hle_call_guest(hle_resolve("LoadIconA"),2,icon_args);
        return !(ca && cb && ca!=cb && ca==ca2 && icon_handle && icon_handle==icon_again && !absent && icon_data_va && icon_data_size==2216);
    }
    if (!strcmp(argv[1],"--gpu-pad-boot")) {
        SDL_JoystickID id=fy_gamepad_attach_test();
        if (!id) return 67;
        fprintf(stderr,"[诊断模式] 显式附加 SDL 虚拟手柄 %u，不代表物理设备\n",id);
    }
    fprintf(stderr,"[启动] 进入原版CRT的重编译入口\n");
    uint32_t rc = hle_call_guest(img.entry,0,NULL);
    fprintf(stderr,"[返回] EAX=%08X 进入次数=%llu（不代表游戏启动成功）\n",rc,entered);
    return 68;
}
