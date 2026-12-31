/* SPDX-License-Identifier: GPL-3.0-only */
/* 首个 SDL_GPU 颜色目标验证：用实际渲染通道清屏，随后拷贝两个像素，
 * 通过 Fence 等待 GPU 完成。验证仅在诊断阶段执行，正式帧循环不能同步回读。 */
#include "gpu_targets.h"
#include "shaders/rgb565_spv.h"
#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#endif
#include <string.h>

/* 真实资源的创建与释放由一对颜色目标共同管理。失败时清理已经取得的资源，
 * 不保留部分初始化的对象，也不自动选择软件驱动。 */
void fy_gpu_pair_destroy(FYColorPair *pair) {
    if (pair->device) {
        /* 交换链依赖窗口及设备，先解除绑定再释放颜色目标。 */
        fy_gpu_pair_release_window(pair);
        for (unsigned i=0;i<2;i++) if (pair->targets[i]) SDL_ReleaseGPUTexture(pair->device,pair->targets[i]);
        if (pair->pack) SDL_ReleaseGPUComputePipeline(pair->device,pair->pack);
        if (pair->screen_sampler) SDL_ReleaseGPUSampler(pair->device,pair->screen_sampler);
        if (pair->unpack) SDL_ReleaseGPUComputePipeline(pair->device,pair->unpack);
        if (pair->upload) SDL_ReleaseGPUTransferBuffer(pair->device,pair->upload);
        if (pair->packed) SDL_ReleaseGPUBuffer(pair->device,pair->packed);
        SDL_DestroyGPUDevice(pair->device);
    }
    memset(pair,0,sizeof(*pair));
}
int fy_gpu_pair_create(FYColorPair *pair, Uint32 width, Uint32 height) {
    if (pair->device || !width || !height) return 3;
    fprintf(stderr,"[GPU 诊断] 请求 Vulkan 双颜色目标尺寸=%ux%u\n",width,height);
    pair->device=SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV,false,"vulkan");
    if (!pair->device) { fprintf(stderr,"[GPU 诊断] Vulkan 设备创建失败：%s\n",SDL_GetError()); return 4; }
    /* 后端名只说明使用 Vulkan，另记物理设备名以区分硬件和软件渲染。 */
    fprintf(stderr,"[GPU 诊断] 适配器=%s\n",SDL_GetStringProperty(SDL_GetGPUDeviceProperties(pair->device),
        SDL_PROP_GPU_DEVICE_NAME_STRING,"未知"));
    fprintf(stderr,"[GPU 诊断] 实际设备=%s 目标=%ux%u\n",SDL_GetGPUDeviceDriver(pair->device),width,height);
    /* 原版 RGB565 只用于逻辑描述；真实颜色目标采用 RGBA8，避免重复 CPU 转换。 */
    SDL_GPUTextureCreateInfo info={.type=SDL_GPU_TEXTURETYPE_2D,
        .format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage=SDL_GPU_TEXTUREUSAGE_COLOR_TARGET|SDL_GPU_TEXTUREUSAGE_SAMPLER,
        .width=width,.height=height,.layer_count_or_depth=1,.num_levels=1,
        .sample_count=SDL_GPU_SAMPLECOUNT_1};
    for (unsigned i=0;i<2;i++) {
        pair->targets[i]=SDL_CreateGPUTexture(pair->device,&info);
        if (!pair->targets[i]) {
            fprintf(stderr,"[GPU 诊断] 颜色目标 %u 创建失败：%s\n",i,SDL_GetError());
            fy_gpu_pair_destroy(pair); return 5;
        }
    }
    pair->width=width; pair->height=height;
    fprintf(stderr,"[GPU 诊断] 两张 RGBA8 颜色目标已实际创建\n");
    return 0;
}

/* 必须在创建窗口的线程上绑定和呈现；保留 SDL 默认 SDR + VSYNC。
 * 游戏的逻辑前后缓冲继续由 DirectDraw 层交换，窗口交换链是独立宿主资源。 */
bool fy_gpu_pair_claim_window(FYColorPair *pair, SDL_Window *window) {
    if (!pair || !pair->device || !window || pair->window)
        return SDL_SetError("交换链绑定参数无效");
    if (!SDL_ClaimWindowForGPUDevice(pair->device,window)) return false;
    pair->window=window;
    fprintf(stderr,"[交换链] 已绑定 SDL 窗口，初始模式 SDR/VSync\n");
    return true;
}
void fy_gpu_pair_release_window(FYColorPair *pair) {
    if (!pair || !pair->device || !pair->window) return;
    SDL_ReleaseWindowFromGPUDevice(pair->device,pair->window);
    pair->window=NULL;
}
/* Flip 后将前表面直接复制到当前交换链图像。
 * 不把 GPU 交换链指针保存到 Guest，也不等待 CPU 回读。
 * 使用最近邻缩放；当前桌面窗口固定640×480，避免输入与逻辑坐标失配。 */
bool fy_gpu_pair_present(FYColorPair *pair) {
    if (!pair || !pair->device || !pair->window || !pair->targets[0])
        return SDL_SetError("交换链未绑定或前表面无效");
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(pair->device);
    if (!cmd) return false;
    SDL_GPUTexture *swap=NULL;
    Uint32 w=0,h=0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd,pair->window,&swap,&w,&h)) {
        /* 只有未成功获取交换链图像的命令缓冲允许取消。 */
        SDL_CancelGPUCommandBuffer(cmd);
        return false;
    }
    if (!swap) {
        /* 最小化等情况 SDL 合法返回空图像；不把它当成已呈现帧。 */
        if (!SDL_CancelGPUCommandBuffer(cmd)) return false;
        ++pair->skipped;
        return true;
    }
    /* 有真实交换链图像后必须提交，不能取消。
     * 保持4:3逻辑图像比例；按实际像素尺寸居中，不拉伸。 */
    SDL_Rect source={0,0,pair->width,pair->height};
    SDL_Rect view=fy_view_rect(w,h,pair->width,pair->height);
    if (pair->ui_only) {
        /* 裁掉可能残留上个三维帧内容的侧边，只把菜单区域铺到居中位置。 */
        source=fy_view_rect(pair->width,pair->height,4,3);
        SDL_Rect menu=fy_view_rect(view.w,view.h,4,3);
        view=(SDL_Rect){view.x+menu.x,view.y+menu.y,menu.w,menu.h};
    }
    Uint32 dst_w=view.w,dst_h=view.h;
    if (dst_w && dst_h) {
        SDL_GPUBlitInfo info={
            .source={.texture=pair->targets[0],.x=source.x,.y=source.y,.w=source.w,.h=source.h},
            .destination={.texture=swap,.x=view.x,.y=view.y,.w=dst_w,.h=dst_h},
            .load_op=SDL_GPU_LOADOP_CLEAR,.clear_color={0,0,0,1},
            .filter=SDL_GPU_FILTER_NEAREST
        };
        SDL_BlitGPUTexture(cmd,&info);
    }
    if (!SDL_SubmitGPUCommandBuffer(cmd)) return false;
    if (dst_w && dst_h) ++pair->presented; else ++pair->skipped;
    return true;
}

/* 清屏写入指定实际纹理；命令提交后由 SDL 管理资源同步。 */
bool fy_gpu_pair_clear(FYColorPair *pair, unsigned index, SDL_FColor color) {
    if (!pair->device || index>=2 || !pair->targets[index]) return false;
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(pair->device);
    if (!cmd) return false;
    SDL_GPUColorTargetInfo target={.texture=pair->targets[index],.clear_color=color,
        .load_op=SDL_GPU_LOADOP_CLEAR,.store_op=SDL_GPU_STOREOP_STORE};
    SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,&target,1,NULL);
    if (!pass) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_EndGPURenderPass(pass);
    return SDL_SubmitGPUCommandBuffer(cmd);
}

/* 单像素回读只供独立回归测试使用；正式游戏调用不等待 GPU。 */
bool fy_gpu_pair_read_pixel(FYColorPair *pair, unsigned index, Uint8 rgba[4]) {
    if (!pair->device || index>=2 || !pair->targets[index] || !rgba) return false;
    SDL_GPUDevice *device=pair->device;
    SDL_GPUTransferBufferCreateInfo info={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,.size=256};
    SDL_GPUTransferBuffer *buffer=SDL_CreateGPUTransferBuffer(device,&info);
    SDL_GPUCommandBuffer *cmd=NULL;
    SDL_GPUFence *fence=NULL;
    bool ok=false;
    if (!buffer) goto done;
    cmd=SDL_AcquireGPUCommandBuffer(device);
    if (!cmd) goto done;
    SDL_GPUCopyPass *pass=SDL_BeginGPUCopyPass(cmd);
    if (!pass) goto done;
    SDL_GPUTextureRegion region={.texture=pair->targets[index],.x=pair->width/2,.y=pair->height/2,.w=1,.h=1,.d=1};
    SDL_GPUTextureTransferInfo dst={.transfer_buffer=buffer,.pixels_per_row=64,.rows_per_layer=1};
    SDL_DownloadFromGPUTexture(pass,&region,&dst); SDL_EndGPUCopyPass(pass);
    fence=SDL_SubmitGPUCommandBufferAndAcquireFence(cmd); cmd=NULL;
    if (!fence || !SDL_WaitForGPUFences(device,true,&fence,1)) goto done;
    const Uint8 *bytes=SDL_MapGPUTransferBuffer(device,buffer,false);
    if (!bytes) goto done;
    memcpy(rgba,bytes,4); SDL_UnmapGPUTransferBuffer(device,buffer); ok=true;
done:
    if (cmd) SDL_CancelGPUCommandBuffer(cmd);
    if (fence) SDL_ReleaseGPUFence(device,fence);
    if (buffer) SDL_ReleaseGPUTransferBuffer(device,buffer);
    return ok;
}

/* 锁定逻辑表面时只读回目标尺寸的 RGB565 数据。
 * 独立 PPM 截图保留原始尺寸与颜色，方便检查渲染结果。 */
static bool pack_surface(FYColorPair *pair,unsigned index,SDL_GPUCommandBuffer *cmd,
                         SDL_GPUBuffer *output,SDL_Surface *target) {
    // 计算管线按设备复用。使用 texelFetch，采样位置由着色器按逻辑尺寸确定。
    SDL_GPUDevice *dev=pair->device;
    if (!pair->pack) {
        SDL_GPUComputePipelineCreateInfo info={.code=(const Uint8*)pack565_spv,.code_size=sizeof(pack565_spv),
            .entrypoint="main",.format=SDL_GPU_SHADERFORMAT_SPIRV,.num_samplers=1,
            .num_readwrite_storage_buffers=1,.num_uniform_buffers=1,.threadcount_x=8,.threadcount_y=8,.threadcount_z=1};
        pair->pack=SDL_CreateGPUComputePipeline(dev,&info);
        if (!pair->pack) return false;
    }
    if (!pair->screen_sampler) {
        SDL_GPUSamplerCreateInfo sampler={.min_filter=SDL_GPU_FILTER_NEAREST,.mag_filter=SDL_GPU_FILTER_NEAREST};
        pair->screen_sampler=SDL_CreateGPUSampler(dev,&sampler);
        if (!pair->screen_sampler) return false;
    }
    SDL_GPUStorageBufferReadWriteBinding dst={.buffer=output};
    SDL_GPUComputePass *pass=SDL_BeginGPUComputePass(cmd,NULL,0,&dst,1);
    if (!pass) return false;
    SDL_BindGPUComputePipeline(pass,pair->pack);
    SDL_GPUTextureSamplerBinding src={.texture=pair->targets[index],.sampler=pair->screen_sampler};
    SDL_BindGPUComputeSamplers(pass,0,&src,1);
    SDL_Rect rect=fy_view_rect(pair->width,pair->height,target->w,target->h);
    int params[8]={rect.x,rect.y,rect.w,rect.h,target->w,target->h};
    SDL_PushGPUComputeUniformData(cmd,0,params,sizeof(params));
    SDL_DispatchGPUCompute(pass,(target->w+15)/16,(target->h+7)/8,1);
    SDL_EndGPUComputePass(pass);
    return true;
}

static bool read_target(FYColorPair *pair,unsigned index,const char *path,SDL_Surface *target) {
    if (!pair || !pair->device || index>=2 || !pair->targets[index] || (!path && !target) ||
        !pair->width || !pair->height) return false;
    SDL_GPUDevice *dev=pair->device;
    /* 传输缓冲的尺寸为 Uint32。桌面模式不预设固定的显示器尺寸上限。 */
    if (target && (target->format!=SDL_PIXELFORMAT_RGB565 || target->w<=0 || target->h<=0)) return false;
    Uint64 row_bytes=target?((Uint64)target->w*2+3)&~3ULL:((Uint64)pair->width*4+255)&~255ULL;
    Uint32 rows=target?(Uint32)target->h:pair->height;
    if (row_bytes>INT32_MAX || row_bytes*rows>UINT32_MAX) return false;
    Uint32 pitch=(Uint32)row_bytes,bytes=pitch*rows;
    SDL_GPUBuffer *packed=NULL;
    SDL_GPUTransferBufferCreateInfo info={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,.size=bytes};
    SDL_GPUTransferBuffer *buffer=SDL_CreateGPUTransferBuffer(dev,&info);
    SDL_GPUCommandBuffer *cmd=NULL;
    SDL_GPUFence *fence=NULL;
    const Uint8 *mapped=NULL;
    Uint8 *row=NULL;
    FILE *file=NULL;
    bool ok=false,created=false;
    if (!buffer) goto done;
    cmd=SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) goto done;
    if (target) {
        SDL_GPUBufferCreateInfo storage={.usage=SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE,.size=bytes};
        packed=SDL_CreateGPUBuffer(dev,&storage);
        if (!packed || !pack_surface(pair,index,cmd,packed,target)) goto done;
    }
    SDL_GPUCopyPass *copy=SDL_BeginGPUCopyPass(cmd);
    if (!copy) goto done;
    if (target) {
        SDL_GPUBufferRegion from={.buffer=packed,.size=bytes};
        SDL_GPUTransferBufferLocation to={.transfer_buffer=buffer};
        SDL_DownloadFromGPUBuffer(copy,&from,&to);
    } else {
        SDL_GPUTextureRegion from={.texture=pair->targets[index],.w=pair->width,.h=pair->height,.d=1};
        SDL_GPUTextureTransferInfo to={.transfer_buffer=buffer,.pixels_per_row=pitch/4u,.rows_per_layer=pair->height};
        SDL_DownloadFromGPUTexture(copy,&from,&to);
    }
    SDL_EndGPUCopyPass(copy);
    fence=SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    cmd=NULL;
    if (!fence || !SDL_WaitForGPUFences(dev,true,&fence,1)) goto done;
    mapped=SDL_MapGPUTransferBuffer(dev,buffer,false);
    if (!mapped) goto done;
    // 来宾锁定后会立即读像素，此处只复制已完成缩放和打包的行。
    if (target) {
        for (Uint32 y=0;y<rows;y++)
            memcpy((Uint8*)target->pixels+(size_t)y*target->pitch,mapped+(size_t)y*pitch,target->w*2);
        ok=true;
        goto done;
    }
    row=SDL_malloc(pair->width*3u);
    if (!row) goto done;
    /* 排他创建避免覆盖已有截图。失败时只删除本次创建的残缺文件。 */
#ifdef _WIN32
    /* 旧版 Windows C 运行库不支持 fopen 的 x 标志，使用文件描述符完成排他创建。 */
    int fd=_open(path,_O_BINARY|_O_WRONLY|_O_CREAT|_O_EXCL,_S_IREAD|_S_IWRITE);
    if (fd<0) goto done;
    file=_fdopen(fd,"wb");
    if (!file) { _close(fd); remove(path); goto done; }
#else
    file=fopen(path,"wbx");
#endif
    if (!file) goto done;
    created=true;
    if (fprintf(file,"P6\n%u %u\n255\n",pair->width,pair->height)<0) goto done;
    for (Uint32 y=0;y<pair->height;y++) {
        const Uint8 *src=mapped+(size_t)y*pitch;
        for (Uint32 x=0;x<pair->width;x++) memcpy(row+3u*x,src+4u*x,3);
        if (fwrite(row,3,pair->width,file)!=pair->width) goto done;
    }
    ok=true;
done:
    if (file && fclose(file)!=0) ok=false;
    if (created && !ok) remove(path);
    SDL_free(row);
    if (packed) SDL_ReleaseGPUBuffer(dev,packed);
    if (mapped) SDL_UnmapGPUTransferBuffer(dev,buffer);
    if (cmd) SDL_CancelGPUCommandBuffer(cmd);
    if (fence) SDL_ReleaseGPUFence(dev,fence);
    if (buffer) SDL_ReleaseGPUTransferBuffer(dev,buffer);
    return ok;
}

int fy_gpu_targets_probe(Uint32 width, Uint32 height) {
    FYColorPair pair={0};
    int rc=fy_gpu_pair_create(&pair,width,height);
    if (rc) return rc;
    SDL_GPUDevice *device=pair.device;
    SDL_GPUTexture **targets=pair.targets;
    SDL_GPUTransferBuffer *download=NULL;
    SDL_GPUCommandBuffer *cmd=NULL;
    SDL_GPUFence *fence=NULL;
    rc=5;
    /* 每个读回区域只有一个像素。使用256字节行距、512字节偏移来兼容后端拷贝对齐。
     * 读取两个不同颜色，证明纹理身份与内容均没有混淆。 */
    SDL_GPUTransferBufferCreateInfo transfer={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,.size=1024};
    download=SDL_CreateGPUTransferBuffer(device,&transfer);
    if (!download) goto failed;
    cmd=SDL_AcquireGPUCommandBuffer(device);
    if (!cmd) goto failed;
    const SDL_FColor colors[2]={{1,0,0,1},{0,1,0,1}};
    for (unsigned i=0;i<2;i++) {
        SDL_GPUColorTargetInfo target={.texture=targets[i],.clear_color=colors[i],
            .load_op=SDL_GPU_LOADOP_CLEAR,.store_op=SDL_GPU_STOREOP_STORE};
        SDL_GPURenderPass *pass=SDL_BeginGPURenderPass(cmd,&target,1,NULL);
        if (!pass) goto failed;
        SDL_EndGPURenderPass(pass);
    }
    SDL_GPUCopyPass *copy=SDL_BeginGPUCopyPass(cmd);
    if (!copy) goto failed;
    for (unsigned i=0;i<2;i++) {
        SDL_GPUTextureRegion region={.texture=targets[i],.x=width/2,.y=height/2,.w=1,.h=1,.d=1};
        SDL_GPUTextureTransferInfo dst={.transfer_buffer=download,.offset=512*i,.pixels_per_row=64,.rows_per_layer=1};
        SDL_DownloadFromGPUTexture(copy,&region,&dst);
    }
    SDL_EndGPUCopyPass(copy);
    /* 提交后命令缓冲归 SDL 管理；无论 Fence 成功与否均不能再次取消。 */
    fence=SDL_SubmitGPUCommandBufferAndAcquireFence(cmd); cmd=NULL;
    if (!fence || !SDL_WaitForGPUFences(device,true,&fence,1)) goto failed;
    const Uint8 *data=SDL_MapGPUTransferBuffer(device,download,false);
    if (!data) goto failed;
    const Uint8 red[4]={255,0,0,255}, green[4]={0,255,0,255};
    int ok=!memcmp(data,red,4) && !memcmp(data+512,green,4);
    fprintf(stderr,"[GPU 诊断] 回读 RGBA=%u,%u,%u,%u / %u,%u,%u,%u\n",
            data[0],data[1],data[2],data[3],data[512],data[513],data[514],data[515]);
    SDL_UnmapGPUTransferBuffer(device,download);
    if (!ok) { fprintf(stderr,"[GPU 诊断] 清屏回读不一致\n"); rc=6; goto done; }
    fprintf(stderr,"[GPU 诊断] 双颜色目标清屏和像素回读通过（非游戏帧）\n"); rc=0;
    goto done;
failed:
    fprintf(stderr,"[GPU 诊断] GPU 命令或回读失败：%s\n",SDL_GetError());
done:
    /* 无论在哪个步骤失败，都释放实际已经取得的资源。仅取消尚未提交的命令。 */
    if (cmd) SDL_CancelGPUCommandBuffer(cmd);
    if (fence) SDL_ReleaseGPUFence(device,fence);
    if (download) SDL_ReleaseGPUTransferBuffer(device,download);
    fy_gpu_pair_destroy(&pair);
    return rc;
}

/* 采样纹理与场景颜色、深度目标分离。纹理格式统一 RGBA8，不要求 GPU 支持旧 RGB565。 */
SDL_GPUTexture *fy_gpu_texture_create(SDL_GPUDevice *device, Uint32 width, Uint32 height) {
    if (!device || !width || !height || width>4096 || height>4096 ||
        !SDL_GPUTextureSupportsFormat(device,SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            SDL_GPU_TEXTURETYPE_2D,SDL_GPU_TEXTUREUSAGE_SAMPLER|SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE)) return NULL;
    SDL_GPUTextureCreateInfo info={.type=SDL_GPU_TEXTURETYPE_2D,.format=SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage=SDL_GPU_TEXTUREUSAGE_SAMPLER|SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE,.width=width,.height=height,.layer_count_or_depth=1,
        .num_levels=1,.sample_count=SDL_GPU_SAMPLECOUNT_1};
    return SDL_CreateGPUTexture(device,&info);
}
/* 保留原版 RGB565 字节和行跨度，交给计算着色器展开颜色和处理色键。 */
bool fy_gpu_texture_upload_keyed(FYColorPair *pair, SDL_GPUTexture *texture, Uint32 width, Uint32 height,
                           SDL_PixelFormat format, const void *pixels, Uint32 pitch, bool keyed, Uint32 low, Uint32 high) {
    SDL_GPUDevice *device=pair?pair->device:NULL;
    if (!device || !texture || !pixels || !width || !height || width>4096 || height>4096 ||
        format!=SDL_PIXELFORMAT_RGB565 || pitch<width*2 || pitch>INT32_MAX || (keyed && (low>high || high>0xffffu))) return false;
    /* 两个 RGB565 像素装进一个无符号整数，主机只复制原始字节。 */
    Uint32 row=(width*2+3u)&~3u,bytes=row*height;
    if (!pair->unpack) {
        SDL_GPUComputePipelineCreateInfo info={
            .code=(const Uint8*)rgb565_spv,.code_size=sizeof(rgb565_spv),
            .entrypoint="main",.format=SDL_GPU_SHADERFORMAT_SPIRV,
            .num_readonly_storage_buffers=1,.num_readwrite_storage_textures=1,
            .num_uniform_buffers=1,.threadcount_x=8,.threadcount_y=8,.threadcount_z=1};
        pair->unpack=SDL_CreateGPUComputePipeline(device,&info);
        if (!pair->unpack) return false;
    }
    // 两块缓冲都创建成功后才替换，旧命令使用的资源由 SDL 延迟释放。
    if (bytes>pair->capacity) {
        SDL_GPUTransferBufferCreateInfo transfer={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,.size=bytes};
        SDL_GPUBufferCreateInfo storage={.usage=SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ,.size=bytes};
        SDL_GPUTransferBuffer *upload=SDL_CreateGPUTransferBuffer(device,&transfer);
        if (!upload) return false;
        SDL_GPUBuffer *packed=SDL_CreateGPUBuffer(device,&storage);
        if (!packed) { SDL_ReleaseGPUTransferBuffer(device,upload); return false; }
        if (pair->upload) SDL_ReleaseGPUTransferBuffer(device,pair->upload);
        if (pair->packed) SDL_ReleaseGPUBuffer(device,pair->packed);
        pair->upload=upload;
        pair->packed=packed;
        pair->capacity=bytes;
    }
    Uint8 *mapped=SDL_MapGPUTransferBuffer(device,pair->upload,true);
    if (!mapped) return false;
    if (pitch==row && row==width*2) memcpy(mapped,pixels,bytes);
    else for (Uint32 y=0;y<height;y++) {
        Uint8 *dst=mapped+y*row;
        memcpy(dst,(const Uint8*)pixels+(size_t)y*pitch,width*2);
        if (width&1) memset(dst+width*2,0,2);
    }
    SDL_UnmapGPUTransferBuffer(device,pair->upload);
    SDL_GPUCommandBuffer *cmd=SDL_AcquireGPUCommandBuffer(device);
    if (!cmd) return false;
    SDL_GPUCopyPass *copy=SDL_BeginGPUCopyPass(cmd);
    if (!copy) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_GPUTransferBufferLocation src={.transfer_buffer=pair->upload};
    SDL_GPUBufferRegion dst={.buffer=pair->packed,.size=bytes};
    SDL_UploadToGPUBuffer(copy,&src,&dst,true);
    SDL_EndGPUCopyPass(copy);
    // 颜色展开和源色键比较一次完成，直接写入后续绘制要采样的纹理。
    SDL_GPUStorageTextureReadWriteBinding output={.texture=texture};
    SDL_GPUComputePass *pass=SDL_BeginGPUComputePass(cmd,&output,1,NULL,0);
    if (!pass) { SDL_CancelGPUCommandBuffer(cmd); return false; }
    SDL_BindGPUComputePipeline(pass,pair->unpack);
    SDL_BindGPUComputeStorageBuffers(pass,0,&pair->packed,1);
    Uint32 params[]={width,height,keyed?low:1,keyed?high:0};
    SDL_PushGPUComputeUniformData(cmd,0,params,sizeof(params));
    SDL_DispatchGPUCompute(pass,(width+7)/8,(height+7)/8,1);
    SDL_EndGPUComputePass(pass);
    return SDL_SubmitGPUCommandBuffer(cmd);
}
bool fy_gpu_texture_upload(FYColorPair *pair, SDL_GPUTexture *texture, Uint32 width, Uint32 height,
                           SDL_PixelFormat format, const void *pixels, Uint32 pitch) {
    return fy_gpu_texture_upload_keyed(pair,texture,width,height,format,pixels,pitch,false,0,0);
}
/* 仅用于诊断回归：对采样纹理提交一次像素下载并等待 Fence。 */
bool fy_gpu_texture_read(SDL_GPUDevice *device, SDL_GPUTexture *texture, Uint32 x, Uint32 y, Uint8 rgba[4]) {
    if (!device || !texture || !rgba) return false;
    SDL_GPUTransferBufferCreateInfo info={.usage=SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,.size=256};
    SDL_GPUTransferBuffer *buffer=SDL_CreateGPUTransferBuffer(device,&info);
    SDL_GPUCommandBuffer *cmd=NULL; SDL_GPUFence *fence=NULL;
    bool ok=false;
    if (!buffer) return false;
    cmd=SDL_AcquireGPUCommandBuffer(device);
    if (!cmd) goto done;
    SDL_GPUCopyPass *pass=SDL_BeginGPUCopyPass(cmd);
    if (!pass) goto done;
    SDL_GPUTextureRegion region={.texture=texture,.x=x,.y=y,.w=1,.h=1,.d=1};
    SDL_GPUTextureTransferInfo dst={.transfer_buffer=buffer,.pixels_per_row=64,.rows_per_layer=1};
    SDL_DownloadFromGPUTexture(pass,&region,&dst); SDL_EndGPUCopyPass(pass);
    fence=SDL_SubmitGPUCommandBufferAndAcquireFence(cmd); cmd=NULL;
    if (!fence || !SDL_WaitForGPUFences(device,true,&fence,1)) goto done;
    const Uint8 *data=SDL_MapGPUTransferBuffer(device,buffer,false);
    if (!data) goto done;
    memcpy(rgba,data,4); SDL_UnmapGPUTransferBuffer(device,buffer); ok=true;
done:
    if (cmd) SDL_CancelGPUCommandBuffer(cmd);
    if (fence) SDL_ReleaseGPUFence(device,fence);
    SDL_ReleaseGPUTransferBuffer(device,buffer);
    return ok;
}

bool fy_gpu_pair_capture_ppm(FYColorPair *pair,unsigned index,const char *path) {
    return read_target(pair,index,path,NULL);
}
bool fy_gpu_pair_read_surface(FYColorPair *pair,unsigned index,SDL_Surface *target) {
    return read_target(pair,index,NULL,target);
}
