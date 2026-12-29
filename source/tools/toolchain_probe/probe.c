/* SPDX-License-Identifier: GPL-3.0-only */
#include <windows.h>
#include <pthread.h>
#include <stdio.h>
extern int check_cpp(void);

/* 在真正的系统线程中写入调用者的变量，验证 pthread 创建及等待。 */
static void *worker(void *p) {
    *(int *)p = 42;
    return NULL;
}

int main(void) {
    /* 分配并释放一页可写内存，确认 Windows 原生 API 能正常链接执行。 */
    void *page = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!page) return 1;
    *(int *)page = 0;
    pthread_t thread;
    if (pthread_create(&thread, NULL, worker, page)) {
        VirtualFree(page, 0, MEM_RELEASE);
        return 2;
    }
    if (pthread_join(thread, NULL)) return 3;
    int ok = *(int *)page == 42 && check_cpp() == 42;
    if (!VirtualFree(page, 0, MEM_RELEASE)) return 4;
    puts(ok ? "Toolchain smoke test passed" : "Toolchain smoke test failed");
    return ok ? 0 : 5;
}
