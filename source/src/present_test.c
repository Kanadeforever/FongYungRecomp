/* SPDX-License-Identifier: GPL-3.0-only */
/* 独立验证双颜色目标和真实 Vulkan 交换链的生命周期。
 * 无界面后端可以提供 Vulkan headless surface，但不代表屏幕可见。
 * 桌面模式必须实际使用 X11/Wayland；两种结果在日志中明确区分。 */
#include "gpu_targets.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    bool desktop=argc==2 && !strcmp(argv[1],"--desktop");
    if (argc!=1 && !desktop) return 64;
    int rc=1;
    SDL_Window *window=NULL;
    FYColorPair pair={0};
    if (!desktop && !SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER,"offscreen",SDL_HINT_OVERRIDE))
        goto done;
    if (!SDL_Init(SDL_INIT_VIDEO)) goto done;
    const char *driver=SDL_GetCurrentVideoDriver();
    if (!driver || (desktop && strcmp(driver,"x11") && strcmp(driver,"wayland"))) {
        SDL_SetError("桌面模式必须使用实际桌面视频后端");
        goto done;
    }
    fprintf(stderr,"[交换链回归] SDL 视频驱动=%s；%s\n",driver,desktop?"桌面":"无界面 Vulkan surface");
    /* 故意使用不同长宽比的宿主窗口，检查实际交换链支持居中缩放。
     * 游戏宿主当前固定原版640×480；这里仅验证呈现模块本身。 */
    window=SDL_CreateWindow("FongYungRecomp 交换链回归",800,480,0);
    if (!window || fy_gpu_pair_create(&pair,640,480)) goto done;
    if (fy_gpu_pair_present(&pair) || fy_gpu_pair_claim_window(&pair,NULL)) goto done;
    if (!fy_gpu_pair_claim_window(&pair,window)) goto done;
    /* 重复绑定不允许覆盖已有窗口，避免泄漏交换链。 */
    if (fy_gpu_pair_claim_window(&pair,window)) goto done;
    const SDL_FColor colors[2]={{1,0,0,1},{0,1,0,1}};
    for (unsigned i=0;i<2;i++)
        if (!fy_gpu_pair_clear(&pair,i,colors[i])) goto done;
    /* 通过真实 GPU 读回检查前后缓冲不同，并在交换时呈现。
     * 读回只用于这一独立测试，不属于游戏正常呈现路径。 */
    const Uint8 expected[2][4]={{255,0,0,255},{0,255,0,255}};
    for (unsigned i=0;i<8;i++) {
        SDL_PumpEvents();
        Uint8 rgba[4];
        if (!fy_gpu_pair_read_pixel(&pair,0,rgba) || memcmp(rgba,expected[i%2],4))
            goto done;
        if (!fy_gpu_pair_present(&pair)) goto done;
        SDL_GPUTexture *front=pair.targets[0];
        pair.targets[0]=pair.targets[1];
        pair.targets[1]=front;
    }
    if (pair.presented!=8 || pair.skipped) goto done;
    /* 解除绑定后不允许提交，随后重新绑定同一个窗口并呈现。 */
    fy_gpu_pair_release_window(&pair);
    fy_gpu_pair_release_window(&pair);
    if (pair.window || fy_gpu_pair_present(&pair)) goto done;
    if (!fy_gpu_pair_claim_window(&pair,window) || !fy_gpu_pair_present(&pair) ||
        pair.presented!=9 || pair.skipped) goto done;
    if (!SDL_WaitForGPUIdle(pair.device)) goto done;
    fprintf(stderr,"[交换链回归] 已提交=%llu 跳过=%llu，双颜色目标、重复绑定拒绝、释放及重绑：通过\n",
        (unsigned long long)pair.presented,(unsigned long long)pair.skipped);
    rc=0;
done:
    if (rc) fprintf(stderr,"[交换链回归] 失败：%s\n",SDL_GetError());
    /* GPU 交换链必须早于窗口销毁。释放失败路径上已创建的资源。 */
    fy_gpu_pair_destroy(&pair);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return rc;
}
