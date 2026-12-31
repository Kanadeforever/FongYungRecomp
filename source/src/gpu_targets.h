/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FY_GPU_TARGETS_H
#define FY_GPU_TARGETS_H
#include <SDL3/SDL.h>
/* 画面和鼠标共用同一个居中矩形，奇数像素的余量留在右侧或下方。 */
static inline SDL_Rect fy_view_rect(int w,int h,int logical_w,int logical_h) {
    int width=w,height=h;
    if ((Sint64)w*logical_h>(Sint64)h*logical_w)
        width=(int)((Sint64)h*logical_w/logical_h);
    else
        height=(int)((Sint64)w*logical_h/logical_w);
    return (SDL_Rect){(w-width)/2,(h-height)/2,width,height};
}
/* 真实 GPU 颜色目标的所有权集中在同一个设备内，Guest 表面不保存宿主指针。 */
typedef struct {
    SDL_GPUDevice *device;
    SDL_GPUTexture *targets[2];
    /* 同一设备的 RGB565 上传共用计算管线与可轮换缓冲。 */
    SDL_GPUComputePipeline *unpack,*pack;
    SDL_GPUSampler *screen_sampler;
    SDL_GPUTransferBuffer *upload;
    SDL_GPUBuffer *packed;
    Uint32 capacity;
    Uint32 width, height;
    bool ui_only; /* 纯菜单帧只呈现中央 4:3 区域。 */
    SDL_Window *window; /* 仅桌面模式绑定，不拥有 SDL 窗口本体。 */
    Uint64 presented, skipped; /* 区分真实提交和最小化时无交换链图像。 */
} FYColorPair;
int fy_gpu_pair_create(FYColorPair *pair, Uint32 width, Uint32 height);
/* 直接提交整面颜色清屏，不等待 Fence；失败返回 false。 */
bool fy_gpu_pair_clear(FYColorPair *pair, unsigned index, SDL_FColor color);
/* 仅供测试：等待已提交的绘制并读取一个中心像素。 */
bool fy_gpu_pair_read_pixel(FYColorPair *pair, unsigned index, Uint8 rgba[4]);
void fy_gpu_pair_destroy(FYColorPair *pair);
/* 真实窗口绑定与呈现，使用同一 GPU 设备，不经过 CPU 像素回读。 */
bool fy_gpu_pair_claim_window(FYColorPair *pair, SDL_Window *window);
void fy_gpu_pair_release_window(FYColorPair *pair);
/* SDL 没有提供可用交换链图像时为正常跳过；通过 presented/skipped 区分。 */
bool fy_gpu_pair_present(FYColorPair *pair);
/* 仅用于显式诊断：保存指定颜色目标到新的 PPM 文件，不覆盖旧文件。 */
bool fy_gpu_pair_read_surface(FYColorPair *pair,unsigned index,SDL_Surface *target);
bool fy_gpu_pair_capture_ppm(FYColorPair *pair, unsigned index, const char *path);
/* SDL 视频子系统须已初始化。真实创建两张 GPU 颜色目标并验证回读；
 * 不创建 Guest COM 对象、不执行游戏绘制、不用于正常帧循环。 */
int fy_gpu_targets_probe(Uint32 width, Uint32 height);
/* 创建并上传普通 RGBA8 采样纹理。输入为原版 RGB565；转换只在上传时发生。
 * 正常路径不等待 GPU；调用者拥有返回的纹理。 */
SDL_GPUTexture *fy_gpu_texture_create(SDL_GPUDevice *device, Uint32 width, Uint32 height);
bool fy_gpu_texture_upload(FYColorPair *pair, SDL_GPUTexture *texture, Uint32 width, Uint32 height,
                           SDL_PixelFormat format, const void *pixels, Uint32 pitch);
/* 原版色键按原始 RGB565 范围比较，只把匹配像素的 Alpha 置零。 */
bool fy_gpu_texture_upload_keyed(FYColorPair *pair, SDL_GPUTexture *texture, Uint32 width, Uint32 height,
                           SDL_PixelFormat format, const void *pixels, Uint32 pitch, bool keyed, Uint32 low, Uint32 high);
/* 仅回归使用：下载指定像素，验证上传后的实际颜色。 */
bool fy_gpu_texture_read(SDL_GPUDevice *device, SDL_GPUTexture *texture, Uint32 x, Uint32 y, Uint8 rgba[4]);
#endif
