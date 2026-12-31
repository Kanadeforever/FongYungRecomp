/* SPDX-License-Identifier: GPL-3.0-only */
/* 复用固定 SDL3 上游 2D GPU renderer 的已编译着色器；源归档保留 SDL 原许可。
 * 使用 SDL_GPU 公共 API 创建本项目的管线，不依赖 SDL 私有 C 函数或额外着色器编译器。 */
#include "gpu_sprite.h"
#include <string.h>
#include <stddef.h>
#include "tri_texture.vert.spv.h"
#include "texture_rgba.frag.spv.h"
#include "tri_texture.vert.dxil.h"
#include "texture_rgba.frag.dxil.h"
/* 输入布局与上游 tri_texture 顶点着色器完全对应。 */
typedef struct { float x,y,r,g,b,a,u,v; } SpriteVertex;
void fy_sprite_destroy(SDL_GPUDevice *device,FYSpriteRenderer *renderer) {
    if (renderer->pipeline) SDL_ReleaseGPUGraphicsPipeline(device,renderer->pipeline);
    if (renderer->sampler) SDL_ReleaseGPUSampler(device,renderer->sampler);
    if (renderer->vertices) SDL_ReleaseGPUBuffer(device,renderer->vertices);
    if (renderer->upload) SDL_ReleaseGPUTransferBuffer(device,renderer->upload);
    memset(renderer,0,sizeof(*renderer));
}
/* Vulkan 使用 SPIR-V，未来同一接口可使用 D3D12 DXIL；当前仅实际测试 Vulkan。 */
static bool init_renderer(SDL_GPUDevice *device,FYSpriteRenderer *renderer) {
    if (renderer->pipeline) return true;
    SDL_GPUShaderFormat formats=SDL_GetGPUShaderFormats(device);
    SDL_GPUShaderCreateInfo vs={.entrypoint="main",.stage=SDL_GPU_SHADERSTAGE_VERTEX,.num_uniform_buffers=1};
    SDL_GPUShaderCreateInfo fs={.entrypoint="main",.stage=SDL_GPU_SHADERSTAGE_FRAGMENT,.num_uniform_buffers=1,.num_samplers=1};
    if (formats&SDL_GPU_SHADERFORMAT_SPIRV) {
        vs.format=fs.format=SDL_GPU_SHADERFORMAT_SPIRV;
        vs.code=tri_texture_vert_spv; vs.code_size=sizeof(tri_texture_vert_spv);
        fs.code=texture_rgba_frag_spv; fs.code_size=sizeof(texture_rgba_frag_spv);
    } else if (formats&SDL_GPU_SHADERFORMAT_DXIL) {
        vs.format=fs.format=SDL_GPU_SHADERFORMAT_DXIL;
        vs.code=tri_texture_vert_dxil; vs.code_size=sizeof(tri_texture_vert_dxil);
        fs.code=texture_rgba_frag_dxil; fs.code_size=sizeof(texture_rgba_frag_dxil);
    } else return SDL_SetError("2D 管线缺少支持的着色器格式");
    SDL_GPUShader *vert=SDL_CreateGPUShader(device,&vs), *frag=SDL_CreateGPUShader(device,&fs);
    if (!vert || !frag) goto fail;
    /* RGB 使用普通直通 Alpha 混合。完全透明的色键像素不改变已有目标。 */
    SDL_GPUColorTargetDescription color={.format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .blend_state={.enable_blend=true,.src_color_blendfactor=SDL_GPU_BLENDFACTOR_SRC_ALPHA,
            .dst_color_blendfactor=SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,.color_blend_op=SDL_GPU_BLENDOP_ADD,
            .src_alpha_blendfactor=SDL_GPU_BLENDFACTOR_ONE,.dst_alpha_blendfactor=SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
            .alpha_blend_op=SDL_GPU_BLENDOP_ADD}};
    SDL_GPUVertexBufferDescription buffer={.slot=0,.pitch=sizeof(SpriteVertex),.input_rate=SDL_GPU_VERTEXINPUTRATE_VERTEX};
    SDL_GPUVertexAttribute attrs[]={
        {.location=0,.buffer_slot=0,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,.offset=offsetof(SpriteVertex,x)},
        {.location=1,.buffer_slot=0,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,.offset=offsetof(SpriteVertex,r)},
        {.location=2,.buffer_slot=0,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,.offset=offsetof(SpriteVertex,u)}};
    SDL_GPUGraphicsPipelineCreateInfo info={.vertex_shader=vert,.fragment_shader=frag,.primitive_type=SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .vertex_input_state={.vertex_buffer_descriptions=&buffer,.num_vertex_buffers=1,.vertex_attributes=attrs,.num_vertex_attributes=3},
        .rasterizer_state={.fill_mode=SDL_GPU_FILLMODE_FILL,.cull_mode=SDL_GPU_CULLMODE_NONE,.enable_depth_clip=true},
        .multisample_state={.sample_count=SDL_GPU_SAMPLECOUNT_1},
        .target_info={.color_target_descriptions=&color,.num_color_targets=1}};
    renderer->pipeline=SDL_CreateGPUGraphicsPipeline(device,&info);
    SDL_ReleaseGPUShader(device,vert); vert=NULL;
    SDL_ReleaseGPUShader(device,frag); frag=NULL;
    /* 原版 1:1 BltFast 采用最近点采样，避免色键边缘被插值污染。 */
    SDL_GPUSamplerCreateInfo sampler={.min_filter=SDL_GPU_FILTER_NEAREST,.mag_filter=SDL_GPU_FILTER_NEAREST,
        .address_mode_u=SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,.address_mode_v=SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_w=SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE};
    SDL_GPUBufferCreateInfo vb={.usage=SDL_GPU_BUFFERUSAGE_VERTEX,.size=6*sizeof(SpriteVertex)*SDL_arraysize(renderer->sources)};
    SDL_GPUTransferBufferCreateInfo transfer={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,.size=vb.size};
    renderer->sampler=SDL_CreateGPUSampler(device,&sampler);
    renderer->vertices=SDL_CreateGPUBuffer(device,&vb);
    renderer->upload=SDL_CreateGPUTransferBuffer(device,&transfer);
    if (renderer->pipeline && renderer->sampler && renderer->vertices && renderer->upload) return true;
fail:
    if (vert) SDL_ReleaseGPUShader(device,vert);
    if (frag) SDL_ReleaseGPUShader(device,frag);
    fy_sprite_destroy(device,renderer); return false;
}
bool fy_sprite_draw(SDL_GPUDevice *device,FYSpriteRenderer *renderer,SDL_GPUTexture *target,
                    Uint32 target_w,Uint32 target_h,SDL_GPUTexture *source,Uint32 source_w,Uint32 source_h,
                    SDL_Rect src,SDL_Rect dst) {
    if (!device || !target || !source || !target_w || !target_h || !source_w || !source_h || !init_renderer(device,renderer)) return false;
    /* 两个三角形组成矩形。坐标使用目标像素，UV 使用源纹理相对坐标。 */
    float l=(float)dst.x,t=(float)dst.y,r=(float)(dst.x+dst.w),b=(float)(dst.y+dst.h);
    float u0=(float)src.x/source_w,v0=(float)src.y/source_h,u1=(float)(src.x+src.w)/source_w,v1=(float)(src.y+src.h)/source_h;
    SpriteVertex vertices[]={{l,t,1,1,1,1,u0,v0},{r,t,1,1,1,1,u1,v0},{l,b,1,1,1,1,u0,v1},
                             {l,b,1,1,1,1,u0,v1},{r,t,1,1,1,1,u1,v0},{r,b,1,1,1,1,u1,v1}};
    if (renderer->count && (renderer->target!=target || renderer->count==SDL_arraysize(renderer->sources)) &&
        !fy_sprite_flush(device,renderer)) return false;
    if (!renderer->count) {
        renderer->mapped=SDL_MapGPUTransferBuffer(device,renderer->upload,true);
        if (!renderer->mapped) return false;
        renderer->target=target;
        renderer->width=target_w;
        renderer->height=target_h;
    }
    memcpy(renderer->mapped+renderer->count*sizeof(vertices),vertices,sizeof(vertices));
    renderer->sources[renderer->count++]=source;
    return renderer->recording || fy_sprite_flush(device,renderer);
}

/* 按原版顺序逐张绑定纹理，避免打乱重叠图块的透明混合。 */
bool fy_sprite_flush(SDL_GPUDevice *device,FYSpriteRenderer *renderer) {
    Uint32 count=renderer->count;
    if (!count) return true;
    renderer->count=0;
    SDL_UnmapGPUTransferBuffer(device,renderer->upload);
    renderer->mapped=NULL;
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(device);
    if (!cmd) return false;
    SDL_GPUCopyPass *copy=SDL_BeginGPUCopyPass(cmd);
    if (!copy) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_GPUTransferBufferLocation from={.transfer_buffer=renderer->upload};
    SDL_GPUBufferRegion to={.buffer=renderer->vertices,.size=count*6*sizeof(SpriteVertex)};
    SDL_UploadToGPUBuffer(copy,&from,&to,true); SDL_EndGPUCopyPass(copy);
    /* LOAD 保留此前场景；不执行清屏，也不将 GPU 结果读回 CPU。 */
    SDL_GPUColorTargetInfo color={.texture=renderer->target,.load_op=SDL_GPU_LOADOP_LOAD,.store_op=SDL_GPU_STOREOP_STORE};
    SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,&color,1,NULL);
    if (!pass) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_BindGPUGraphicsPipeline(pass,renderer->pipeline);
    SDL_GPUBufferBinding vb={.buffer=renderer->vertices}; SDL_BindGPUVertexBuffers(pass,0,&vb,1);
    /* 与 SDL 上游着色器的 MVP 布局一致，将左上角像素坐标转成裁剪坐标。 */
    float mvp[16]={2.0f/renderer->width,0,0,0,0,-2.0f/renderer->height,0,0,0,0,1,0,-1,1,0,1};
    float constants[4]={1,0,0,0};
    SDL_PushGPUVertexUniformData(cmd,0,mvp,sizeof(mvp)); SDL_PushGPUFragmentUniformData(cmd,0,constants,sizeof(constants));
    for (Uint32 i=0;i<count;i++) {
        SDL_GPUTextureSamplerBinding sb={.texture=renderer->sources[i],.sampler=renderer->sampler};
        SDL_BindGPUFragmentSamplers(pass,0,&sb,1);
        SDL_DrawGPUPrimitives(pass,6,1,i*6,0);
    }
    SDL_EndGPURenderPass(pass);
    return SDL_SubmitGPUCommandBuffer(cmd);
}
