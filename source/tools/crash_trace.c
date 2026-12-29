/* SPDX-License-Identifier: GPL-3.0-only */
/* Linux x86-64 独立崩溃定位辅助模块。只在单独的诊断 ELF 中链接，
 * 不改变正常宿主或 Guest 的异常处理方式。 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <unistd.h>
#include <ucontext.h>

/* 这些寄存器由静态重编译宿主保存。当前函数地址不是精确指令地址，
 * 需要结合宿主 RIP 和派生 C 代码定位原版指令。 */
extern uint32_t g_cur_func,g_esp,g_eax,g_ebx,g_ecx,g_edx;

/* 信号处理期间不能调用 printf 或动态分配内存；固定缓冲区输出十六进制。 */
static void hex(uint64_t v) {
    char a[17];
    for (int i=15;i>=0;--i) {
        a[i]="0123456789abcdef"[v&15];
        v>>=4;
    }
    a[16]=' ';
    (void)write(2,a,17);
}

/* 记录致命访问的 Guest 寄存器、实际宿主地址和指令地址，然后结束诊断进程。
 * 不尝试修复或跳过错误指令，也不会将 SIGSEGV 当作正常游戏退出。 */
static void crash(int s,siginfo_t *info,void *ctx) {
    ucontext_t *u=ctx;
    const char msg[]="\n[crash] guest esp eax ebx ecx edx fault rip: ";
    (void)write(2,msg,sizeof(msg)-1);
    hex(g_cur_func); hex(g_esp); hex(g_eax); hex(g_ebx); hex(g_ecx); hex(g_edx);
    hex((uintptr_t)info->si_addr); hex(u->uc_mcontext.gregs[REG_RIP]);
    (void)write(2,"\n",1);
    _exit(128+s);
}

/* 可选诊断程序启动时安装信号处理器；正常构建不链接本文件。 */
__attribute__((constructor)) static void init(void) {
    struct sigaction a={.sa_sigaction=crash,.sa_flags=SA_SIGINFO};
    sigemptyset(&a.sa_mask);
    if (sigaction(SIGSEGV,&a,0)!=0) _exit(125);
}
