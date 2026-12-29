/* SPDX-License-Identifier: GPL-3.0-only */
/* 物理机上只复制开发版 EXE，双击后在旁边的 assets 目录读取游戏资源。 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* CPU 时间按一个逻辑核折算。进程值含所有工作线程，可大于 100%。 */
static unsigned long long cpu_time(HANDLE handle,int thread) {
    FILETIME created,exited,kernel,user;
    BOOL ok=thread?GetThreadTimes(handle,&created,&exited,&kernel,&user):
                   GetProcessTimes(handle,&created,&exited,&kernel,&user);
    if (!ok) return 0;
    return ((unsigned long long)kernel.dwHighDateTime<<32)+kernel.dwLowDateTime+
           ((unsigned long long)user.dwHighDateTime<<32)+user.dwLowDateTime;
}

void fy_report_cpu(unsigned long long now) {
    static unsigned long long last,process,main_thread;
    unsigned long long p=cpu_time(GetCurrentProcess(),0),t=cpu_time(GetCurrentThread(),1);
    /* FILETIME 每毫秒一万计数，用同一区间的墙钟时间作分母。 */
    if (last && now>last && p>=process && t>=main_thread && process && main_thread)
        fprintf(stderr,"[CPU] 单核折算 进程=%.1f%% 主线程=%.1f%%\n",
            (double)(p-process)/(100*(now-last)),(double)(t-main_thread)/(100*(now-last)));
    last=now; process=p; main_thread=t;
}

static int startup_error(const wchar_t *message) {
    MessageBoxW(NULL,message,L"FongYungRecomp",MB_OK|MB_ICONERROR);
    return 0;
}

/* 未处理的宿主异常也需要记录位置。只输出程序相对地址，不尝试恢复已损坏的状态。 */
static LONG WINAPI report_exception(EXCEPTION_POINTERS *error) {
    extern unsigned fy_current_function(void);
    fprintf(stderr,"[宿主异常] code=%08lX RVA=%llX 原版函数=%08X\n",
        error->ExceptionRecord->ExceptionCode,
        (unsigned long long)(error->ContextRecord->Rip-(uintptr_t)GetModuleHandleW(NULL)),fy_current_function());
    return EXCEPTION_CONTINUE_SEARCH;
}

int fy_windows_start(void) {
    /* 从快捷方式或文件管理器启动时，当前目录可能与程序所在目录不同。 */
    wchar_t path[32768];
    DWORD n=GetModuleFileNameW(NULL,path,32768);
    if (!n || n>=32768 || !wcsrchr(path,L'\\')) return 0;
    *wcsrchr(path,L'\\')=0;
    if (!SetCurrentDirectoryW(path)) return startup_error(L"无法进入游戏目录。");
    if (!SetCurrentDirectoryW(L"assets"))
        return startup_error(L"请将游戏目录命名为 assets，放在开发版程序旁边。");

    /* 每次启动重建开发日志，关闭逐函数跟踪，避免大量重复输出。 */
    if (!freopen("..\\FongYungRecomp.log","wb",stderr))
        return startup_error(L"无法写入开发日志，请将游戏放在可写目录。");
    setvbuf(stderr,NULL,_IONBF,0);
    SetUnhandledExceptionFilter(report_exception);
    _putenv("FY_HLE_TRACE=0");
    /* 优先使用系统繁中字库。没有繁中语言包时允许自备字体。 */
    if (!getenv("FY_FONT_CJK")) {
        const char *names[]={"mingliu.ttc","msjh.ttc","msyh.ttc"};
        char windows[MAX_PATH],setting[MAX_PATH+64];
        UINT len=GetWindowsDirectoryA(windows,MAX_PATH);
        if (len && len<MAX_PATH) {
            for (unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++) {
                snprintf(setting,sizeof(setting),"FY_FONT_CJK=%s\\Fonts\\%s",windows,names[i]);
                if (GetFileAttributesA(strchr(setting,'=')+1)!=INVALID_FILE_ATTRIBUTES) {
                    _putenv(setting);
                    break;
                }
            }
        }
    }
    if (!getenv("FY_FONT_CJK")) return startup_error(L"请安装中文字体，或设置 FY_FONT_CJK 指向繁体中文字体。");
    return 1;
}
