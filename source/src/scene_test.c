/* SPDX-License-Identifier: GPL-3.0-only */
/* 独立 GPU 回归：使用真实颜色、深度和采样纹理，检查变换、纹理调制和遮挡。
 * 不加载游戏，也不将此结果视为实际场景验收。 */
#include "gpu_scene.h"
#include "gpu_targets.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static bool clear_depth(SDL_GPUDevice *d,SDL_GPUTexture *depth) {
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(d);
    if (!cmd) return false;
    SDL_GPUDepthStencilTargetInfo info={.texture=depth,.clear_depth=1,
        .load_op=SDL_GPU_LOADOP_CLEAR,.store_op=SDL_GPU_STOREOP_STORE,
        .stencil_load_op=SDL_GPU_LOADOP_DONT_CARE,.stencil_store_op=SDL_GPU_STOREOP_DONT_CARE};
    SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,NULL,0,&info);
    if(!pass) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_EndGPURenderPass(pass); return SDL_SubmitGPUCommandBuffer(cmd);
}
static bool pixel(FYColorPair *pair,Uint32 x,Uint32 y,int r,int g,int b) {
    Uint8 p[4];
    if(!fy_gpu_texture_read(pair->device,pair->targets[1],x,y,p)) return false;
    fprintf(stderr,"[三维回读] (%u,%u)=%u,%u,%u,%u 期望=%d,%d,%d,255\n",x,y,p[0],p[1],p[2],p[3],r,g,b);
    return abs(p[0]-r)<=1 && abs(p[1]-g)<=1 && abs(p[2]-b)<=1 && p[3]==255;
}
/* 独立验证方向光、环境光、自发光、法线逆转置与非法变换。
 * 这些参考颜色不依赖游戏资产，也不依赖 GPU 驱动的结果。 */
static bool lighting_test(void) {
    float world[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    FYLighting m={.diffuse={1,0.5f,0,1},.ambient={0,1,0},.emissive={0,0,0.25f},.global_ambient={0,0.25f,0}};
    FYSceneLight l={.direction={0,-2,0},.color={1,1,1}};
    FYNormalVertex v[3]={{.ny=1},{.ny=-1},{.nx=1,.ny=1}};
    FYLitVertex out[3];
    if(!fy_scene_light(out,v,3,world,&m,&l,1) ||
       out[0].diffuse!=0xffffbf40u || out[1].diffuse!=0xff004040u) return false;
    /* 点光源位于正上方两单位，线性衰减为一半；缩短范围后只剩环境光和自发光。 */
    /* 眼点在光源一侧时，正向法线得到全部镜面颜色，背面与禁用光源保持零。 */
    float view[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,-3,0,1};
    if (!fy_scene_eye(m.eye,view) || m.eye[1]!=3) return false;
    m.specular[0]=.2f; m.specular[1]=m.specular[2]=.02f; m.power=.25f;
    if (!fy_scene_light(out,v,3,world,&m,&l,1) || out[0].specular!=0x00330505u || out[1].specular) return false;
    l.no_specular=true;
    if (!fy_scene_light(out,v,3,world,&m,&l,1) || out[0].specular) return false;
    l.no_specular=false;
    m.power=0;
    FYSceneLight point={.point=true,.position={0,2,0},.range=3,.attenuation={0,1,0},.color={1,1,1}};
    if (!fy_scene_light(out,v,3,world,&m,&point,1) || out[0].diffuse!=0xff808040u) return false;
    point.range=1;
    if (!fy_scene_light(out,v,3,world,&m,&point,1) || out[0].diffuse!=0xff004040u) return false;
    /* 同一个点光源加锥角。朝下命中，转向侧面时只剩环境光和自发光。 */
    point.range=3;
    point.spot=true;
    point.theta=.6f; point.phi=1.0f; point.falloff=1;
    point.direction[1]=-1;
    if (!fy_scene_light(out,v,3,world,&m,&point,1) || out[0].diffuse!=0xff808040u) return false;
    point.direction[0]=1; point.direction[1]=0;
    if (!fy_scene_light(out,v,3,world,&m,&point,1) || out[0].diffuse!=0xff004040u) return false;
    /* 非均匀缩放使 (1,1,0) 法线变为归一化的 (0.5,1,0)，红色应约为228。 */
    world[0]=2;
    if(!fy_scene_light(out,v,3,world,&m,&l,1) || ((out[2].diffuse>>16)&255)!=228) return false;
    if(!fy_scene_light(out,v,3,world,&m,NULL,0) || out[0].diffuse!=0xff004040u) return false;
    world[0]=0;
    /* 压扁 X 轴时仅 X 法线保留。镜像时原来的正面变成背面。 */
    FYNormalVertex side={.nx=1};
    FYSceneLight left={.direction={-1,0,0},.color={1,1,1}};
    if(!fy_scene_light(out,&side,1,world,&m,&left,1) || out[0].diffuse!=0xffffbf40u) return false;
    world[0]=-1;
    if(!fy_scene_light(out,&side,1,world,&m,&left,1) || out[0].diffuse!=0xff004040u) return false;
    world[0]=0;
    /* 地面点击标记从零宽高开始，两个轴同时消失时没有可照亮的三角形。 */
    world[5]=0; world[9]=0.967715f; world[10]=0.252046f;
    if(!fy_scene_light(out,v,3,world,&m,&l,1) || out[0].diffuse!=0xff004040u) return false;
    fprintf(stderr,"[法线光照参考] 方向光正反面、环境光、自发光、逆转置、无光源及奇异矩阵：通过\n");
    return true;
}
int main(void) {
    if(!lighting_test()) { fprintf(stderr,"[法线光照参考] 失败\n"); return 1; }
    int rc=1;
    FYColorPair pair={0}; FYSceneRenderer renderer={0};
    SDL_GPUTexture *depth=NULL,*texture=NULL;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER,"offscreen");
    if(!SDL_Init(SDL_INIT_VIDEO) || fy_gpu_pair_create(&pair,64,64)) goto done;
    SDL_GPUTextureCreateInfo di={.type=SDL_GPU_TEXTURETYPE_2D,.format=SDL_GPU_TEXTUREFORMAT_D16_UNORM,
        .usage=SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,.width=64,.height=64,.layer_count_or_depth=1,
        .num_levels=1,.sample_count=SDL_GPU_SAMPLECOUNT_1};
    depth=SDL_CreateGPUTexture(pair.device,&di);
    /* 奇数宽度的 RGB565 回读每行有填充，最后一个有效像素也应保持红色。 */
    SDL_Surface *screen=SDL_CreateSurface(15,10,SDL_PIXELFORMAT_RGB565);
    bool packed=screen && fy_gpu_pair_clear(&pair,1,(SDL_FColor){1,0,0,1}) &&
        fy_gpu_pair_read_surface(&pair,1,screen);
    if (packed) {
        for (int y=0;y<screen->h;y++) {
            Uint16 *row=(Uint16*)((Uint8*)screen->pixels+y*screen->pitch);
            for (int x=0;x<screen->w;x++) packed &= row[x]==0xf800;
        }
    }
    SDL_DestroySurface(screen);
    if (!packed) goto done;
    texture=fy_gpu_texture_create(pair.device,1,1);
    /* RGB565 = 红255、绿约130、蓝约66；实际 GPU 采样值用于检查调制。 */
    Uint16 texel=0xfc08; Uint8 tex_rgba[4];
    if(!depth || !texture || !fy_gpu_texture_upload(&pair,texture,1,1,SDL_PIXELFORMAT_RGB565,&texel,2) ||
       !fy_gpu_texture_read(pair.device,texture,0,0,tex_rgba) ||
       !fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    FYSceneState state={.z_enable=1,.z_write=1,.z_func=4,.cull=1,.mag_filter=1,.min_filter=1,.address=1,
        .viewport={.w=64,.h=64,.max_depth=1}};
    /* 非单位变换：平移后再缩放，检查矩阵乘法顺序及 GPU 位置布局。 */
    float world[16]={1,0,0,0,0,1,0,0,0,0,1,0,0.5f,0,0,1};
    float view[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    float proj[16]={0.5f,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    float mvp[16]; fy_scene_mvp(mvp,world,view,proj);
    if(mvp[12]!=0.25f || mvp[0]!=0.5f) goto done;
    FYLitVertex v[3]={{-.5f,-.5f,.3f,0,0xffff0000,0,0,0},
        {.5f,-.5f,.3f,0,0xffff0000,0,0,0},{0,.5f,.3f,0,0xffff0000,0,0,0}};
    Uint16 indices[]={0,1,2};
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,tex_rgba[0],0,0) || !pixel(&pair,24,32,0,0,0)) goto done;
    /* 较远绿色三角形必须被近处红色遮挡，证明 Z 不再固定为0。 */
    for(int k=0;k<3;k++) {v[k].z=.7f;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,tex_rgba[0],0,0)) goto done;
    /* 更近的蓝色三角形覆盖红色；同一管线、缓冲及采样器应当复用。 */
    SDL_GPUGraphicsPipeline *old=renderer.pipeline; SDL_GPUBuffer *old_v=renderer.vertices;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0xff0000ff;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,0,tex_rgba[2]) || old!=renderer.pipeline || old_v!=renderer.vertices) goto done;
    /* 禁止深度写入：较远的后续绘制仍可通过原始深度值。 */
    if(!clear_depth(pair.device,depth)) goto done;
    state.z_write=0;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0xffff0000;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3)) goto done;
    state.z_write=1;
    for(int k=0;k<3;k++) {v[k].z=.7f;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,tex_rgba[1],0)) goto done;
    /* 已知顶点投影到屏幕为左下、右下、上中，绕序是逆时针。
     * D3DCULL_CCW(3) 必须剔除这组三角形；D3DCULL_CW(2) 必须保留。
     * 交换两个索引后应得到相反结果，不能只验证两个模式互补。 */
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    state.cull=3;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,0,0)) goto done;
    Uint16 reverse[]={0,2,1};
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,reverse,3) ||
       !pixel(&pair,40,32,0,tex_rgba[1],0)) goto done;
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    state.cull=2;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,reverse,3) ||
       !pixel(&pair,40,32,0,0,0) ||
       !fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,tex_rgba[1],0)) goto done;
    fprintf(stderr,"[绕序 GPU 回归] D3DCULL_CW/CCW 均保留正确屏幕正面：通过\n");
    /* 将经过参考光照的法线顶点送入相同 GPU 管线，检查实际纹理调制结果。 */
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    state.cull=1;
    FYNormalVertex normals[3];
    for(int k=0;k<3;k++) normals[k]=(FYNormalVertex){v[k].x,v[k].y,v[k].z,0,1,0,v[k].u,v[k].v};
    FYLighting lm={.diffuse={0,0.5f,0,1}};
    FYSceneLight dl={.direction={0,-1,0},.color={1,1,1}};
    /* 同批绘制先写入远处背景，再使用原始法线顶点。验证偏移、光照及单次提交。 */
    FYSceneUniform uniform={0};
    Uint32 prior=renderer.submissions;
    renderer.recording=true;
    if (!fy_scene_uniform(&uniform,world,&lm,&dl,1)) goto done;
    for (int k=0;k<3;k++) v[k].z=0.99f;
    if (!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3)) goto done;
    state.lighting=&uniform;
    state.light_count=1;
    if (!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,normals,3,indices,3) ||
        !fy_scene_flush(pair.device,&renderer) || renderer.submissions!=prior+1 ||
        !pixel(&pair,40,32,0,(tex_rgba[1]*128+127)/255,0)) goto done;
    /* 让最后一个槽的最后一盏灯独自产生绿色，检查跨区偏移与全部光源上限。 */
    FYSceneLight many[FY_GPU_LIGHTS]={0};
    for (unsigned i=0;i<FY_GPU_LIGHTS;i++) many[i].direction[1]=-1;
    many[FY_GPU_LIGHTS-1]=dl;
    state.light_count=FY_GPU_LIGHTS;
    if (!fy_scene_uniform(&uniform,world,&lm,many,FY_GPU_LIGHTS) ||
        !fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth) ||
        !fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,normals,3,indices,3) ||
        !fy_scene_flush(pair.device,&renderer) || !pixel(&pair,40,32,0,128,0)) goto done;
    state.lighting=NULL;
    state.light_count=0;
    renderer.recording=false;
    if (!fy_scene_light(v,normals,3,world,&lm,&dl,1)) goto done;
    fprintf(stderr,"[法线光照 GPU 回归] 双绘制单批次及真实纹理调制通过\n");
    /* 色键必须同时保护颜色与深度：近处透明几何不遮挡随后绘制的远处几何。
     * 关闭色键后使用相同纹理，RGB 仍应可见，证明不是上传时清除了颜色。 */
    if(!fy_gpu_texture_upload_keyed(&pair,texture,1,1,SDL_PIXELFORMAT_RGB565,&texel,2,true,texel,texel) ||
       !fy_gpu_texture_read(pair.device,texture,0,0,tex_rgba) || tex_rgba[3]!=0 ||
       !fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    state.color_key=true;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0xffff0000;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,0,0)) goto done;
    state.color_key=false;
    for(int k=0;k<3;k++) {v[k].z=.7f;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,tex_rgba[1],0)) goto done;
    /* 启用色键时，非色键像素仍须写入颜色与深度。 */
    if(!fy_gpu_texture_upload_keyed(&pair,texture,1,1,SDL_PIXELFORMAT_RGB565,&texel,2,true,0,0) ||
       !fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    state.color_key=true;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0xffff0000;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,tex_rgba[0],0,0)) goto done;
    for(int k=0;k<3;k++) {v[k].z=.7f;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,tex_rgba[0],0,0)) goto done;
    /* 色键纹理的透明像素即使带非零镜面色，也不能覆盖背景或深度。 */
    state.specular=true;
    state.color_key=true;
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,1,1}) || !clear_depth(pair.device,depth) ||
       !fy_gpu_texture_upload_keyed(&pair,texture,1,1,SDL_PIXELFORMAT_RGB565,&texel,2,true,texel,texel)) goto done;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0xff000000;v[k].specular=0x00330505;}
    if (!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
        !pixel(&pair,40,32,0,0,255)) goto done;
    if(!fy_gpu_texture_upload(&pair,texture,1,1,SDL_PIXELFORMAT_RGB565,&texel,2) ||
       !fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,51,5,5)) goto done;
    state.specular=false;
    fprintf(stderr,"[三维色键 GPU 回归] 透明像素不写颜色及深度、关闭色键恢复 RGB、不透明像素遮挡：通过\n");
    /* 无纹理路径必须独立于采样器，以原始漫反射颜色执行深度测试。
     * 先画纯色近处几何，再画有纹理的远处几何，检查管线切换和遮挡。 */
    state.color_key=false;
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0xff123456;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,18,52,86)) goto done;
    SDL_GPUGraphicsPipeline *untextured=renderer.pipeline;
    for(int k=0;k<3;k++) {v[k].z=.7f;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,18,52,86) || renderer.pipeline==untextured) goto done;
    fprintf(stderr,"[无纹理 GPU 回归] 纯色、深度及纹理管线切换：通过\n");
    /* 半透明红色叠加在不透明蓝色上；深度写入关闭时不应阻挡随后绘制。 */
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,1,1}) || !clear_depth(pair.device,depth)) goto done;
    state.alpha_blend=true; state.z_write=0;
    for(int k=0;k<3;k++) {v[k].z=.1f;v[k].diffuse=0x80ff0000;}
    Uint8 blend_pixel[4];
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !fy_gpu_texture_read(pair.device,pair.targets[1],40,32,blend_pixel) ||
       abs(blend_pixel[0]-128)>1 || blend_pixel[1]!=0 || abs(blend_pixel[2]-127)>1 ||
       abs(blend_pixel[3]-191)>1) goto done;
    fprintf(stderr,"[Alpha GPU 回归] SRCALPHA/INVSRCALPHA RGBA=%u,%u,%u,%u\n",blend_pixel[0],blend_pixel[1],blend_pixel[2],blend_pixel[3]);
    /* 逆色混合时纯红色只消去目标的红通道，蓝通道保持原值。 */
    state.inverse_color=true;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !fy_gpu_texture_read(pair.device,pair.targets[1],40,32,blend_pixel) ||
       blend_pixel[0]!=0 || blend_pixel[1]!=0 || abs(blend_pixel[2]-127)>1) goto done;
    /* ONE / INVSRCCOLOR 保留红色源，同时让未被源覆盖的蓝色通过。 */
    state.keep_source=true;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !fy_gpu_texture_read(pair.device,pair.targets[1],40,32,blend_pixel) ||
       blend_pixel[0]!=255 || blend_pixel[1]!=0 || abs(blend_pixel[2]-127)>1) goto done;
    state.keep_source=false;
    state.inverse_color=false;
    /* 恢复前一组 Alpha 回归的背景，以便继续独立检查两种加法混合。 */
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,127/255.0f,95/255.0f})) goto done;
    state.additive=true;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !fy_gpu_texture_read(pair.device,pair.targets[1],40,32,blend_pixel) ||
       blend_pixel[0]!=255 || blend_pixel[1]!=0 || abs(blend_pixel[2]-127)>1 ||
       /* 逆色把原 Alpha 191 降至 95，加上源 Alpha 128 后得到 223。 */
       abs(blend_pixel[3]-223)>1) goto done;
    /* 半透明绿光按源 Alpha 叠加，只增加绿色并将 Alpha 限制到 255。 */
    state.scale_source=true;
    for(int k=0;k<3;k++) v[k].diffuse=0x8000ff00;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,255,128,127)) goto done;
    state.scale_source=false;
    /* 源绿 128 平方约为 64，与已有绿色 128 相加。 */
    state.square_source=true;
    for(int k=0;k<3;k++) v[k].diffuse=0xff008000;
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,255,192,127)) goto done;
    state.square_source=false;
    state.additive=false;
    state.alpha_blend=false; state.z_write=1;
    for(int k=0;k<3;k++) {v[k].z=.7f;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,32,0,255,0)) goto done;
    /* 透视回归：原版使用右手系、负 Z 向前，以及非对称投影。
     * 与之前仿射测试不同，这里 W 随深度变化，不能以固定 W=1 通过测试。
     * 近平面 10、远平面 100；投影中心的 NDC 偏移为 (+0.25,-0.25)。 */
    const float ident[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    const float perspective[16]={2,0,0,0,0,2,0,0,-0.25f,0.25f,-100.0f/90.0f,-1,0,0,-1000.0f/90.0f,0};
    /* 原矩阵在 100 之外裁剪，扩展矩阵保持近面 10，并允许视距 100000。 */
    float extended[16]; memcpy(extended,perspective,sizeof(extended));
    if (!fy_scene_extend_far(extended) || extended[10]!=-1 ||
        extended[14]<-10.001f || extended[14]>-9.999f ||
        extended[8]!=perspective[8] || extended[9]!=perspective[9] ||
        (extended[10]*-100000.0f+extended[14])/100000.0f>=1 ||
        (perspective[10]*-100000.0f+perspective[14])/100000.0f<=1) goto done;
    fy_scene_mvp(mvp,ident,ident,perspective);
    state.cull=1; state.z_enable=1; state.z_write=1; state.alpha_blend=false;
    if(!fy_gpu_pair_clear(&pair,1,(SDL_FColor){0,0,0,1}) || !clear_depth(pair.device,depth)) goto done;
    /* 位于 Z=-20 的三角形投影到 NDC 中心附近 (0.25,-0.25)。
     * SDL_GPU 的目标像素坐标 Y 向下，因此应落在 (40,40)，而不是 (40,24)。 */
    v[0]=(FYLitVertex){-3,-3,-20,0,0xffff0000,0,0,0};
    v[1]=(FYLitVertex){3,-3,-20,0,0xffff0000,0,0,0};
    v[2]=(FYLitVertex){0,3,-20,0,0xffff0000,0,0,0};
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,40,255,0,0) || !pixel(&pair,40,24,0,0,0)) goto done;
    state.z_enable=0; state.z_write=0;
    /* 关闭深度比较和写入，确保下面的拒绝来自裁剪而不是深度遮挡。
     * 相同位置但在近平面之前的三角形不能覆盖已经绘制的红色。
     * 将顶点 XY 随 Z 等比缩放，确保投影到同一位置。 */
    for(int k=0;k<3;k++) {v[k].x*=0.25f;v[k].y*=0.25f;v[k].z=-5;v[k].diffuse=0xff00ff00;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,40,255,0,0)) goto done;
    /* 远平面之外以及摄像机背后的顶点也必须被硬件裁剪。 */
    for(int k=0;k<3;k++) {v[k].x*=24;v[k].y*=24;v[k].z=-120;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,40,255,0,0)) goto done;
    for(int k=0;k<3;k++) {v[k].x*=-1;v[k].y*=-1;v[k].z=120;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,40,255,0,0)) goto done;
    state.z_enable=1; state.z_write=1;
    /* 有效的更近三角形应正确遮挡远处三角形。 */
    for(int k=0;k<3;k++) {v[k].x*=-0.125f;v[k].y*=-0.125f;v[k].z=-15;}
    if(!fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,NULL,&state,mvp,v,3,indices,3) ||
       !pixel(&pair,40,40,0,255,0)) goto done;
    fprintf(stderr,"[透视 GPU 回归] 非对称投影、Y 方向、负 Z、近远面、负 W、透视深度：通过\n");
    indices[2]=3;
    if(fy_scene_draw(pair.device,&renderer,pair.targets[1],depth,texture,&state,mvp,v,3,indices,3)) goto done;
    fprintf(stderr,"[三维 GPU 回归] 矩阵、纹理调制、索引、深度遮挡、关闭深度写入、绕序剔除、资源复用：通过\n");
    rc=0;
done:
    if(rc) fprintf(stderr,"[三维 GPU 回归] 失败：%s\n",SDL_GetError());
    if(pair.device) {
        fy_scene_destroy(pair.device,&renderer);
        if(depth) SDL_ReleaseGPUTexture(pair.device,depth);
        if(texture) SDL_ReleaseGPUTexture(pair.device,texture);
    }
    fy_gpu_pair_destroy(&pair); SDL_Quit(); return rc;
}
