/* SPDX-License-Identifier: GPL-3.0-only */
/* 独立 SDL3 接口探针。无界面模式只验证窗口对象生命周期；不冒充实际游戏渲染。 */
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include "gpu_targets.h"
int main(int argc, char **argv) {
    Uint32 width=640,height=480;
    if (argc==3) {
        char *end1,*end2;
        unsigned long w0=strtoul(argv[1],&end1,10),h0=strtoul(argv[2],&end2,10);
        if (*end1 || *end2 || !w0 || !h0 || w0>16384 || h0>16384) return 3;
        width=(Uint32)w0; height=(Uint32)h0;
    } else if (argc!=1) return 3;
    printf("SDL 版本: %d\n",SDL_GetVersion());
    /* 枚举编译进库的 GPU 后端；存在名称不意味着有实际可用的显卡。 */
    int drivers=SDL_GetNumGPUDrivers();
    for(int i=0;i<drivers;++i) printf("GPU 后端: %s\n",SDL_GetGPUDriver(i));
    if(!SDL_SetHint(SDL_HINT_VIDEO_DRIVER,"dummy") || !SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr,"窗口初始化失败: %s\n",SDL_GetError()); return 1;
    }
    SDL_Window *w=SDL_CreateWindow("FongYungRecomp SDL Probe",640,480,SDL_WINDOW_HIDDEN);
    if(!w) { fprintf(stderr,"窗口对象创建失败: %s\n",SDL_GetError()); SDL_Quit(); return 2; }
    int window_width=0,window_height=0;
    if(!SDL_GetWindowSize(w,&window_width,&window_height) || window_width!=640 || window_height!=480) {
        SDL_DestroyWindow(w); SDL_Quit(); return 3;
    }
    printf("窗口对象: %s %dx%d\n",SDL_GetCurrentVideoDriver(),window_width,window_height);
    SDL_DestroyWindow(w);
    SDL_Quit();
    /* dummy 驱动不支持 GPU；切换到 offscreen 再尝试无窗口 Vulkan 设备。 */
    if(!SDL_SetHint(SDL_HINT_VIDEO_DRIVER,"offscreen") || !SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr,"offscreen 初始化失败: %s\n",SDL_GetError()); return 4;
    }
    printf("GPU 测试视频驱动: %s\n",SDL_GetCurrentVideoDriver());
    /* 实际创建、清屏并回读两张目标。失败必须保留非零退出码。 */
    int rc=fy_gpu_targets_probe(width,height);
    SDL_Quit(); return rc;
}
