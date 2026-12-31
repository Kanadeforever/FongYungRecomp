/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FY_GPU_SPRITE_H
#define FY_GPU_SPRITE_H
#include <SDL3/SDL.h>
/* 同一设备只创建一次管线、采样器和可循环复用的顶点传输资源。 */
typedef struct {
    SDL_GPUGraphicsPipeline *pipeline;
    SDL_GPUSampler *sampler;
    SDL_GPUBuffer *vertices;
    SDL_GPUTransferBuffer *upload;
    /* 同一目标的连续矩形共用顶点缓冲。纹理替换及目标切换前提交。 */
    SDL_GPUTexture *target,*sources[128];
    Uint32 width,height,count;
    Uint8 *mapped;
    bool recording;
} FYSpriteRenderer;
bool fy_sprite_flush(SDL_GPUDevice *device,FYSpriteRenderer *renderer);
void fy_sprite_destroy(SDL_GPUDevice *device,FYSpriteRenderer *renderer);
/* 合成使用实际 GPU 采样、三角形和 Alpha 混合，保留目标上原有像素。 */
bool fy_sprite_draw(SDL_GPUDevice *device,FYSpriteRenderer *renderer,SDL_GPUTexture *target,
                    Uint32 target_w,Uint32 target_h,SDL_GPUTexture *source,Uint32 source_w,Uint32 source_h,
                    SDL_Rect source_rect,SDL_Rect target_rect);
#endif
