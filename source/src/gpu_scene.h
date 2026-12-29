/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FY_GPU_SCENE_H
#define FY_GPU_SCENE_H
#include <SDL3/SDL.h>
/* Guest LVERTEX 的第四个 DWORD 是保留字段；不能作为 RHW 使用。 */
typedef struct {
    float x,y,z;
    Uint32 reserved,diffuse,specular;
    float u,v;
} FYLitVertex;
/* D3DVERTEX：与 LVERTEX 等长，但中间三个字段是法线。 */
typedef struct { float x,y,z,nx,ny,nz,u,v; } FYNormalVertex;
/* 定向光采用世界空间方向；材质与全局环境光采用线性浮点数。 */
typedef struct {
    float direction[3], color[3];
    /* 点光源的位置和距离均使用世界坐标，衰减系数依次为常数、一次、二次项。 */
    bool point;
    float position[3],range,attenuation[3];
    bool spot, no_specular;
    float theta,phi,falloff; /* 内锥角、外锥角及两者间的衰减指数。 */
} FYSceneLight;
typedef struct {
    float diffuse[4],ambient[3],emissive[3],global_ambient[3];
    float specular[3],power,eye[3];
} FYLighting;
bool fy_scene_eye(float eye[3],const float view[16]);
/* 为诊断阶段在 CPU 计算漫反射顶点色，再使用现有 GPU 几何管线。
 * 后续可将相同公式迁入 GPU 顶点着色器，避免每帧 CPU 栅格化或同步。 */
bool fy_scene_light(FYLitVertex *out,const FYNormalVertex *in,Uint32 count,
    const float world[16],const FYLighting *material,const FYSceneLight *lights,Uint32 light_count);
/* 只包含本阶段实际消费的固定功能状态。其他状态由调用层显式限制。 */
typedef struct {
    Uint32 z_enable,z_write,z_func,cull,mag_filter,min_filter,address;
    bool alpha_blend; /* 是否启用混合。 */
    bool additive; /* 目标颜色按 ONE 保留。 */
    bool square_source; /* SRCCOLOR / ONE 按源色各通道平方后叠加。 */
    bool scale_source; /* 叠加前先乘源 Alpha。 */
    bool inverse_color; /* 使用源色补数衰减背景。 */
    bool keep_source; /* ONE / INVSRCCOLOR 同时保留源颜色。 */
    bool specular; /* 纹理调制完成后，独立累加镜面颜色。 */
    bool color_key; /* 源色键启用时丢弃完全透明的采样。 */
    SDL_GPUViewport viewport;
} FYSceneState;
/* GPU 对象归同一设备所有。按有效渲染状态复用管线，避免每次切换材质都重编译着色器。 */
typedef struct {
    SDL_GPUGraphicsPipeline *pipeline;
    SDL_GPUSampler *sampler;
    SDL_GPUBuffer *vertices,*indices;
    SDL_GPUTransferBuffer *upload;
    Uint32 vertex_capacity,index_capacity;
    Uint32 mag_filter,min_filter,address;
    /* 仅在首次使用时创建。六种片元程序、七种混合模式、剔除、深度比较、测试和写入。 */
    SDL_GPUGraphicsPipeline *cache[6*7*3*8*2*2];
    Uint32 created;
} FYSceneRenderer;
void fy_scene_destroy(SDL_GPUDevice *device,FYSceneRenderer *renderer);
bool fy_scene_extend_far(float projection[16]);
void fy_scene_mvp(float out[16],const float world[16],const float view[16],const float projection[16]);
/* texture 为 NULL 时直接使用漫反射顶点颜色，不绑定采样器。 */
bool fy_scene_draw(SDL_GPUDevice *device,FYSceneRenderer *renderer,
    SDL_GPUTexture *color,SDL_GPUTexture *depth,SDL_GPUTexture *texture,
    const FYSceneState *state,const float mvp[16],const FYLitVertex *vertices,Uint32 nv,
    const Uint16 *indices,Uint32 ni);
#endif
