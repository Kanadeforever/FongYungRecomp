/* SPDX-License-Identifier: GPL-3.0-only */
/* 支持不透明 RGB565 纹理、预光照漫反射及 CPU 方向光参考计算、
 * 世界/视图/投影、三角形列表及深度。支持源色键丢弃；支持普通 Alpha 混合；镜面高光采用单独的颜色插值，暂不包含距离雾。
 * 复用 SDL 的顶点/片元着色器，XYZ 顶点由固定上游 SPIR-V 派生。 */
#include "gpu_scene.h"
#include <stddef.h>
#include <math.h>
#include <string.h>
#include "fy_scene.vert.spv.h"
#include "texture_rgb.frag.spv.h"
#include "color.frag.spv.h"
#include "fy_scene_key.frag.spv.h"

#include "shaders/specular_spv.h"

typedef struct { float x,y,z,r,g,b,a,u,v,sr,sg,sb; } SceneVertex;

/* D3D 采用行向量，先世界、再视图、最后投影；保留行主序字节布局。
 * SDL 派生顶点着色器使用与其二维 MVP 相同的布局，不在 CPU 做透视除法。 */
static void mul(float out[16],const float a[16],const float b[16]) {
    float r[16];
    for (int i=0;i<4;i++) for (int j=0;j<4;j++) {
        r[4*i+j]=0;
        for (int k=0;k<4;k++) r[4*i+j]+=a[4*i+k]*b[4*k+j];
    }
    memcpy(out,r,sizeof(r));
}
/* 仅匹配近处为 0、远处为 1 的原版透视矩阵。保留近面、偏心投影和视野。
 * 将 far/(far-near) 取极限 1，仅解除 GPU 的有限远平面。 */
bool fy_scene_extend_far(float p[16]) {
    float sign=p[11], depth=p[10]*sign;
    if (fabsf(sign)!=1 || p[3]!=0 || p[7]!=0 || p[15]!=0 ||
        p[2]!=0 || p[6]!=0 || !(depth>1) || !(p[14]<0)) return false;
    float near_z=-p[14]/depth;
    if (!isfinite(near_z) || near_z<=0) return false;
    p[10]=sign; p[14]=-near_z;
    return true;
}

void fy_scene_mvp(float out[16],const float world[16],const float view[16],const float projection[16]) {
    float wv[16]; mul(wv,world,view); mul(out,wv,projection);
}
/* 饱和后量化为原版 D3DCOLOR；不允许负值或大于1的颜色溢出通道。 */
static Uint32 color_byte(float v) {
    return (Uint32)(fminf(1.0f,fmaxf(0.0f,v))*255.0f+0.5f);
}
/* 视图的平移满足 eye * basis + translation = 0。求逆后反推出世界空间眼点。 */
bool fy_scene_eye(float eye[3],const float view[16]) {
    float a=view[0],b=view[1],c=view[2],d=view[4],e=view[5],f=view[6],
          g=view[8],h=view[9],i=view[10];
    float inverse[9]={e*i-f*h,c*h-b*i,b*f-c*e, f*g-d*i,a*i-c*g,c*d-a*f, d*h-e*g,b*g-a*h,a*e-b*d};
    float det=a*inverse[0]+b*inverse[3]+c*inverse[6];
    if (!isfinite(det) || det==0) return false;
    for (unsigned j=0;j<3;j++) {
        eye[j]=-(view[12]*inverse[j]+view[13]*inverse[3+j]+view[14]*inverse[6+j])/det;
        if (!isfinite(eye[j])) return false;
    }
    return true;
}

bool fy_scene_light(FYLitVertex *out,const FYNormalVertex *in,Uint32 count,
    const float world[16],const FYLighting *m,const FYSceneLight *lights,Uint32 light_count) {
    if (!out || !in || !world || !m || (light_count && !lights) || light_count>128)
        return SDL_SetError("无效光照输入");
    /* 法线用世界矩阵的逆转置，不能像位置一样变换，否则非均匀缩放会改变光照方向。
     * 行向量乘逆转置的结果等价于逆矩阵乘列向量。 */
    float a=world[0],b=world[1],c=world[2],d=world[4],e=world[5],f=world[6],
          g=world[8],h=world[9],i=world[10];
    float inv[9]={e*i-f*h,c*h-b*i,b*f-c*e, f*g-d*i,a*i-c*g,c*d-a*f, d*h-e*g,b*g-a*h,a*e-b*d};
    float det=a*inv[0]+b*inv[3]+c*inv[6];
    if(!isfinite(det)) return SDL_SetError("世界矩阵法线变换非有限");
    /* 后面会将法线归一化，除以行列式的绝对值不影响方向，只需处理镜像符号。
     * 压成平面时，伴随矩阵保留垂直于平面的分量。缩成线或点时余子式全零，
     * 没有漫反射贡献。位置、索引和绘制照常提交，不会破坏下一帧的变换。 */
    if(det<0) for(int k=0;k<9;k++) inv[k]=-inv[k];
    /* 光源方向是光线前进方向，计算漫反射时使用其反向单位向量。
     * 每个光源只归一化一次，而不是对每个顶点重复计算。 */
    bool shiny=m->power>0 && (m->specular[0] || m->specular[1] || m->specular[2]);
    FYSceneLight normalized[128];
    for(Uint32 k=0;k<light_count;k++) {
        normalized[k]=lights[k];
        if (lights[k].point && !lights[k].spot) continue;
        const float *l=lights[k].direction;
        float len=hypotf(hypotf(l[0],l[1]),l[2]);
        if(!isfinite(len) || len<=0) return SDL_SetError("无效方向光");
        for(int j=0;j<3;j++) normalized[k].direction[j]=-l[j]/len;
    }
    for(Uint32 k=0;k<count;k++) {
        const FYNormalVertex *v=&in[k];
        float n[3];
        for(int j=0;j<3;j++) n[j]=inv[j*3]*v->nx+inv[j*3+1]*v->ny+inv[j*3+2]*v->nz;
        float len=hypotf(hypotf(n[0],n[1]),n[2]);
        if(!isfinite(len)) return SDL_SetError("无效顶点法线");
        /* 零法线没有漫反射贡献；环境光和自发光仍有效。 */
        if(len>0) for(int j=0;j<3;j++) n[j]/=len;
        float rgb[3],shine[3]={0},point[3],to_eye[3]={0};
        for (unsigned j=0;j<3;j++) {
            point[j]=v->x*world[j]+v->y*world[4+j]+v->z*world[8+j]+world[12+j];
            if (shiny) to_eye[j]=m->eye[j]-point[j];
        }
        float eye_distance=shiny?hypotf(hypotf(to_eye[0],to_eye[1]),to_eye[2]):0;
        if (eye_distance>0) for (unsigned j=0;j<3;j++) to_eye[j]/=eye_distance;
        for(int j=0;j<3;j++) rgb[j]=m->emissive[j]+m->ambient[j]*m->global_ambient[j];
        for(Uint32 l=0;l<light_count;l++) {
            const FYSceneLight *light=&normalized[l];
            const float *dir=light->direction;
            float delta[3],strength=1;
            if (light->point) {
                /* 逐顶点求指向光源的向量，再按距离和原版系数衰减漫反射。 */
                for (int j=0;j<3;j++)
                    delta[j]=light->position[j]-point[j];
                float distance=hypotf(hypotf(delta[0],delta[1]),delta[2]);
                if (distance<=0 || distance>light->range) continue;
                const float *att=light->attenuation;
                float divisor=att[0]+distance*(att[1]+distance*att[2]);
                if (divisor<=0) continue;
                float angular=1;
                if (light->spot) {
                    /* 方向已经取反，与顶点朝光源的向量同向时位于锥轴。 */
                    float cosine=(delta[0]*dir[0]+delta[1]*dir[1]+delta[2]*dir[2])/distance;
                    float inner=cosf(light->theta/2),outer=cosf(light->phi/2);
                    if (cosine<outer) continue;
                    if (cosine<inner)
                        angular=powf((cosine-outer)/(inner-outer),light->falloff);
                }
                strength=angular/divisor;
                for (int j=0;j<3;j++) delta[j]/=distance;
                dir=delta;
            }
            float dot=fmaxf(0,n[0]*dir[0]+n[1]*dir[1]+n[2]*dir[2]);
            for(int j=0;j<3;j++) rgb[j]+=dot*strength*m->diffuse[j]*light->color[j];
            /* 背光顶点不产生镜面贡献。半角向量同时取决于光方向和眼点。 */
            if (shiny && eye_distance>0 && dot>0 && !light->no_specular) {
                float half[3]={dir[0]+to_eye[0],dir[1]+to_eye[1],dir[2]+to_eye[2]};
                float length=hypotf(hypotf(half[0],half[1]),half[2]);
                if (length>0) {
                    float cosine=(n[0]*half[0]+n[1]*half[1]+n[2]*half[2])/length;
                    float weight=powf(fminf(1,fmaxf(0,cosine)),m->power)*strength;
                    for (int j=0;j<3;j++) shine[j]+=weight*m->specular[j]*light->color[j];
                }
            }
        }
        Uint32 color=(color_byte(m->diffuse[3])<<24)|(color_byte(rgb[0])<<16)|(color_byte(rgb[1])<<8)|color_byte(rgb[2]);
        Uint32 spec=(color_byte(shine[0])<<16)|(color_byte(shine[1])<<8)|color_byte(shine[2]);
        out[k]=(FYLitVertex){v->x,v->y,v->z,0,color,spec,v->u,v->v};
    }
    return true;
}
void fy_scene_destroy(SDL_GPUDevice *d,FYSceneRenderer *r) {
    /* SDL 负责延迟释放仍被已提交命令引用的资源。 */
    /* pipeline 只是当前缓存项的别名，所有权统一交给缓存。 */
    for (unsigned i=0;i<SDL_arraysize(r->cache);i++)
        if (r->cache[i]) SDL_ReleaseGPUGraphicsPipeline(d,r->cache[i]);
    if (r->sampler) SDL_ReleaseGPUSampler(d,r->sampler);
    if (r->vertices) SDL_ReleaseGPUBuffer(d,r->vertices);
    if (r->indices) SDL_ReleaseGPUBuffer(d,r->indices);
    if (r->upload) SDL_ReleaseGPUTransferBuffer(d,r->upload);
    memset(r,0,sizeof(*r));
}
static bool pipeline(SDL_GPUDevice *d,FYSceneRenderer *r,const FYSceneState *s,bool textured) {
    /* 不把未知枚举值映射成看似可用的默认值。 */
    static const SDL_GPUCompareOp compare[]={SDL_GPU_COMPAREOP_INVALID,SDL_GPU_COMPAREOP_NEVER,
        SDL_GPU_COMPAREOP_LESS,SDL_GPU_COMPAREOP_EQUAL,SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
        SDL_GPU_COMPAREOP_GREATER,SDL_GPU_COMPAREOP_NOT_EQUAL,SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,SDL_GPU_COMPAREOP_ALWAYS};
    if (s->z_enable>1 || s->z_write>1 || s->z_func<1 || s->z_func>8 || s->cull<1 || s->cull>3 ||
        s->mag_filter<1 || s->mag_filter>2 || s->min_filter<1 || s->min_filter>2 ||
        s->address<1 || s->address>3) return SDL_SetError("不支持的三维状态");
    if (!(SDL_GetGPUShaderFormats(d)&SDL_GPU_SHADERFORMAT_SPIRV))
        return SDL_SetError("当前 XYZ 着色器仅有 Vulkan SPIR-V");
    unsigned shader=!textured?0:s->color_key?2:1;
    /* 每追加一种状态，先乘它的取值数量再加从零开始的编号。范围已在入口检查。 */
    unsigned blend=!s->alpha_blend?0:s->additive?(s->square_source?6:s->scale_source?4:3):s->inverse_color?(s->keep_source?5:2):1;
    unsigned key=((shader+3u*s->specular)*7+blend)*3+(s->cull-1);
    key=(key*8+(s->z_func-1))*4+s->z_enable*2+s->z_write;
    SDL_GPUGraphicsPipeline **slot=&r->cache[key];
    if (!*slot) {
        SDL_GPUShaderCreateInfo vs={.code=fy_scene_vert_spv,.code_size=sizeof(fy_scene_vert_spv),
            .entrypoint="main",.format=SDL_GPU_SHADERFORMAT_SPIRV,.stage=SDL_GPU_SHADERSTAGE_VERTEX,.num_uniform_buffers=1};
        SDL_GPUShaderCreateInfo fs={.code=!textured?color_frag_spv:s->color_key?fy_scene_key_frag_spv:texture_rgb_frag_spv,
            .code_size=!textured?sizeof(color_frag_spv):s->color_key?sizeof(fy_scene_key_frag_spv):sizeof(texture_rgb_frag_spv),
            .entrypoint="main",.format=SDL_GPU_SHADERFORMAT_SPIRV,.stage=SDL_GPU_SHADERSTAGE_FRAGMENT,.num_uniform_buffers=1,.num_samplers=textured?1:0};
        if (s->specular) {
            vs.code=(const Uint8*)specular_vert_spv;
            vs.code_size=sizeof(specular_vert_spv);
            fs.code=(const Uint8*)(!textured?specular_frag_spv:s->color_key?specular_keyed_spv:specular_texture_spv);
            fs.code_size=!textured?sizeof(specular_frag_spv):s->color_key?sizeof(specular_keyed_spv):sizeof(specular_texture_spv);
            fs.num_uniform_buffers=0;
        }
        SDL_GPUShader *v=SDL_CreateGPUShader(d,&vs),*f=SDL_CreateGPUShader(d,&fs);
        SDL_GPUGraphicsPipeline *p=NULL;
        if (v && f) {
            SDL_GPUVertexBufferDescription vb={.slot=0,.pitch=sizeof(SceneVertex),.input_rate=SDL_GPU_VERTEXINPUTRATE_VERTEX};
            SDL_GPUVertexAttribute a[]={
                {.location=0,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,.offset=offsetof(SceneVertex,x)},
                {.location=1,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,.offset=offsetof(SceneVertex,r)},
                {.location=2,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,.offset=offsetof(SceneVertex,u)},
                {.location=3,.format=SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,.offset=offsetof(SceneVertex,sr)}};
            SDL_GPUColorTargetDescription color={.format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM};
            /* 普通透明按源 Alpha 加权。逆色模式只保留目标乘以源色补数，
             * 对 Alpha 通道使用源 Alpha 的补数。 */
            if(s->alpha_blend) color.blend_state=(SDL_GPUColorTargetBlendState){
                .src_color_blendfactor=s->inverse_color?(s->keep_source?SDL_GPU_BLENDFACTOR_ONE:SDL_GPU_BLENDFACTOR_ZERO):SDL_GPU_BLENDFACTOR_SRC_ALPHA,
                .dst_color_blendfactor=s->inverse_color?SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR:SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                .color_blend_op=SDL_GPU_BLENDOP_ADD,
                .src_alpha_blendfactor=s->inverse_color?(s->keep_source?SDL_GPU_BLENDFACTOR_ONE:SDL_GPU_BLENDFACTOR_ZERO):SDL_GPU_BLENDFACTOR_SRC_ALPHA,
                .dst_alpha_blendfactor=SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                .alpha_blend_op=SDL_GPU_BLENDOP_ADD,.enable_blend=true};
            /* D3DCULL_CCW 剔除屏幕上的逆时针三角形，保留顺时针正面。
             * SDL_GPU 的 FRONTFACE 描述保留的正面而不是要剔除的面。
             * 以实际屏幕像素及已知绕序验证，不再混淆正面与被剔除面。 */
            /* ONE / ONE 直接累加源、目标颜色，亮部由归一化颜色目标限幅。 */
            if (blend==3 || blend==4 || blend==6) {
                color.blend_state.src_color_blendfactor=color.blend_state.dst_color_blendfactor=SDL_GPU_BLENDFACTOR_ONE;
                color.blend_state.src_alpha_blendfactor=color.blend_state.dst_alpha_blendfactor=SDL_GPU_BLENDFACTOR_ONE;
            }
            if (blend==4) {
                color.blend_state.src_color_blendfactor=color.blend_state.src_alpha_blendfactor=SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            }
            if (blend==6) {
                color.blend_state.src_color_blendfactor=SDL_GPU_BLENDFACTOR_SRC_COLOR;
                color.blend_state.src_alpha_blendfactor=SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            }
            SDL_GPUGraphicsPipelineCreateInfo info={.vertex_shader=v,.fragment_shader=f,
                .primitive_type=SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
                .vertex_input_state={.vertex_buffer_descriptions=&vb,.num_vertex_buffers=1,.vertex_attributes=a,.num_vertex_attributes=s->specular?4:3},
                .rasterizer_state={.fill_mode=SDL_GPU_FILLMODE_FILL,.cull_mode=s->cull==1?SDL_GPU_CULLMODE_NONE:SDL_GPU_CULLMODE_BACK,
                    .front_face=s->cull==2?SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE:SDL_GPU_FRONTFACE_CLOCKWISE,.enable_depth_clip=true},
                .multisample_state={.sample_count=SDL_GPU_SAMPLECOUNT_1},
                .depth_stencil_state={.compare_op=compare[s->z_func],.enable_depth_test=s->z_enable!=0,
                    .enable_depth_write=s->z_enable && s->z_write},
                .target_info={.color_target_descriptions=&color,.num_color_targets=1,
                    .depth_stencil_format=SDL_GPU_TEXTUREFORMAT_D16_UNORM,.has_depth_stencil_target=true}};
            p=SDL_CreateGPUGraphicsPipeline(d,&info);
        }
        if(v) SDL_ReleaseGPUShader(d,v);
        if(f) SDL_ReleaseGPUShader(d,f);
        if(!p) return false;
        *slot=p;
        ++r->created;
    }
    r->pipeline=*slot;
    if (textured && (!r->sampler || r->mag_filter!=s->mag_filter || r->min_filter!=s->min_filter || r->address!=s->address)) {
        static const SDL_GPUSamplerAddressMode mode[]={SDL_GPU_SAMPLERADDRESSMODE_REPEAT,SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
            SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT,SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE};
        SDL_GPUSamplerCreateInfo info={.mag_filter=s->mag_filter==2?SDL_GPU_FILTER_LINEAR:SDL_GPU_FILTER_NEAREST,
            .min_filter=s->min_filter==2?SDL_GPU_FILTER_LINEAR:SDL_GPU_FILTER_NEAREST,
            .address_mode_u=mode[s->address],.address_mode_v=mode[s->address],.address_mode_w=mode[s->address]};
        SDL_GPUSampler *p=SDL_CreateGPUSampler(d,&info);
        if(!p) return false;
        if(r->sampler) SDL_ReleaseGPUSampler(d,r->sampler);
        r->sampler=p; r->mag_filter=s->mag_filter; r->min_filter=s->min_filter; r->address=s->address;
    }
    return true;
}
/* 缓冲大小按倍数扩容，避免正常绘制反复创建 GPU 对象。 */
static bool buffers(SDL_GPUDevice *d,FYSceneRenderer *r,Uint32 nv,Uint32 ni) {
    Uint32 vb=nv*sizeof(SceneVertex),ib=ni*sizeof(Uint16);
    /* SDL 的拷贝大小采用 4 字节对齐，奇数索引数需要额外填充。 */
    ib=(ib+3u)&~3u;
    if(vb<=r->vertex_capacity && ib<=r->index_capacity) return true;
    Uint32 vc=r->vertex_capacity?r->vertex_capacity:4096,ic=r->index_capacity?r->index_capacity:4096;
    while(vc<vb) vc*=2;
    while(ic<ib) ic*=2;
    SDL_GPUBufferCreateInfo v={.usage=SDL_GPU_BUFFERUSAGE_VERTEX,.size=vc},i={.usage=SDL_GPU_BUFFERUSAGE_INDEX,.size=ic};
    SDL_GPUTransferBufferCreateInfo t={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,.size=vc+ic};
    SDL_GPUBuffer *new_v=SDL_CreateGPUBuffer(d,&v),*new_i=SDL_CreateGPUBuffer(d,&i);
    SDL_GPUTransferBuffer *new_t=SDL_CreateGPUTransferBuffer(d,&t);
    if(!new_v || !new_i || !new_t) {
        if(new_v) SDL_ReleaseGPUBuffer(d,new_v);
        if(new_i) SDL_ReleaseGPUBuffer(d,new_i);
        if(new_t) SDL_ReleaseGPUTransferBuffer(d,new_t);
        return false;
    }
    if(r->vertices) SDL_ReleaseGPUBuffer(d,r->vertices);
    if(r->indices) SDL_ReleaseGPUBuffer(d,r->indices);
    if(r->upload) SDL_ReleaseGPUTransferBuffer(d,r->upload);
    r->vertices=new_v; r->indices=new_i; r->upload=new_t; r->vertex_capacity=vc; r->index_capacity=ic;
    return true;
}
bool fy_scene_draw(SDL_GPUDevice *d,FYSceneRenderer *r,SDL_GPUTexture *color,SDL_GPUTexture *depth,
    SDL_GPUTexture *texture,const FYSceneState *s,const float mvp[16],const FYLitVertex *vertices,
    Uint32 nv,const Uint16 *indices,Uint32 ni) {
    /* 上层负责 Guest 内存边界检查；这里再限定数量，防止宿主缓冲乘法溢出。 */
    if(!d || !r || !color || !depth || !s || !mvp || !vertices || !indices ||
       !nv || nv>65535 || !ni || ni>65535u*3 || ni%3) return SDL_SetError("无效三维绘制输入");
    for(Uint32 k=0;k<ni;k++) if(indices[k]>=nv) return SDL_SetError("索引越界");
    /* 无纹理时不能执行源色键比较，调用者必须关闭该状态。 */
    if(!texture && s->color_key) return SDL_SetError("无纹理绘制不能启用源色键");
    if(!pipeline(d,r,s,texture!=NULL) || !buffers(d,r,nv,ni)) return false;
    unsigned char *mapped=SDL_MapGPUTransferBuffer(d,r->upload,true);
    if(!mapped) return false;
    SceneVertex *out=(SceneVertex *)mapped;
    for(Uint32 k=0;k<nv;k++) {
        const FYLitVertex *v=&vertices[k]; Uint32 c=v->diffuse;
        /* RGB565 无 Alpha，原版 ALPHAOP=SELECTARG2(DIFFUSE)，保留漫反射 Alpha。 */
        out[k]=(SceneVertex){v->x,v->y,v->z,((c>>16)&255)/255.0f,((c>>8)&255)/255.0f,(c&255)/255.0f,((c>>24)&255)/255.0f,v->u,v->v,
            ((v->specular>>16)&255)/255.0f,((v->specular>>8)&255)/255.0f,(v->specular&255)/255.0f};
    }
    Uint32 ib=ni*sizeof(Uint16),padded=(ib+3u)&~3u;
    memcpy(mapped+r->vertex_capacity,indices,ib);
    memset(mapped+r->vertex_capacity+ib,0,padded-ib);
    SDL_UnmapGPUTransferBuffer(d,r->upload);
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(d);
    if(!cmd) return false;
    SDL_GPUCopyPass *copy=SDL_BeginGPUCopyPass(cmd);
    if(!copy) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_GPUTransferBufferLocation from={.transfer_buffer=r->upload};
    SDL_GPUBufferRegion to={.buffer=r->vertices,.size=nv*sizeof(SceneVertex)};
    SDL_UploadToGPUBuffer(copy,&from,&to,true);
    from.offset=r->vertex_capacity; to=(SDL_GPUBufferRegion){.buffer=r->indices,.size=padded};
    SDL_UploadToGPUBuffer(copy,&from,&to,true); SDL_EndGPUCopyPass(copy);
    /* LOAD 保留同一场景之前的颜色与深度。正常路径不等待 GPU。 */
    SDL_GPUColorTargetInfo ct={.texture=color,.load_op=SDL_GPU_LOADOP_LOAD,.store_op=SDL_GPU_STOREOP_STORE};
    SDL_GPUDepthStencilTargetInfo dt={.texture=depth,.load_op=SDL_GPU_LOADOP_LOAD,.store_op=SDL_GPU_STOREOP_STORE,
        .stencil_load_op=SDL_GPU_LOADOP_DONT_CARE,.stencil_store_op=SDL_GPU_STOREOP_DONT_CARE};
    SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,&ct,1,&dt);
    if(!pass) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_BindGPUGraphicsPipeline(pass,r->pipeline);
    SDL_SetGPUViewport(pass,&s->viewport);
    SDL_GPUBufferBinding vb={.buffer=r->vertices},idx={.buffer=r->indices};
    SDL_BindGPUVertexBuffers(pass,0,&vb,1);
    SDL_BindGPUIndexBuffer(pass,&idx,SDL_GPU_INDEXELEMENTSIZE_16BIT);
    /* 纯色片元着色器没有采样器资源，不能绑定空纹理。 */
    if(texture) {
        SDL_GPUTextureSamplerBinding sb={.texture=texture,.sampler=r->sampler};
        SDL_BindGPUFragmentSamplers(pass,0,&sb,1);
    }
    float constants[4]={1,0,0,0};
    SDL_PushGPUVertexUniformData(cmd,0,mvp,64);
    if (!s->specular) SDL_PushGPUFragmentUniformData(cmd,0,constants,sizeof(constants));
    SDL_DrawGPUIndexedPrimitives(pass,ni,1,0,0,0);
    SDL_EndGPURenderPass(pass);
    return SDL_SubmitGPUCommandBuffer(cmd);
}
