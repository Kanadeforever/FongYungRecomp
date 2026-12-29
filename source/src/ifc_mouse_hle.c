/* IFC22 可选力反馈鼠标兼容入口。普通鼠标输入不经过此 SDK；
 * 这里只恢复原版在没有 Immersion 硬件时的对象生命周期和失败语义。 */
#include "win32hle.h"
#include <stdio.h>
#include <string.h>

/* 原版分配 0x30 字节 CImmMouse，MSVC x86 thiscall 从 ECX 传入 this。
 * 构造与析构不清理栈参数，Initialize 清理四个显式参数。 */
static uint32_t mouse_object;
static void mouse_construct(void) {
    uint32_t self = g_ecx;
    if (!self || mouse_object) hle_fatal("IFC22 构造对象无效或重复");
    /* 对象尚无底层硬件接口。调用方紧接着写入自身派生类虚表，
     * 因此不引用未加载 DLL 的虚表地址。未使用的字段保持清零。 */
    memset(hle_ptr(self), 0, 0x30);
    MEM32(self + 0x0c) = 2;
    mouse_object = self;
    fprintf(stderr,"[IFC22] 可选鼠标对象构造 VA=%08X，无力反馈硬件接口\n",self);
    RET(self,0);
}
static void mouse_initialize(void) {
    /* 原版分支明确接受 FALSE，并负责释放派生类对象。
     * 不将普通 SDL 鼠标伪装成具备 Immersion 力反馈能力的设备。 */
    if (g_ecx != mouse_object || !mouse_object || MEM32(mouse_object+0x28) || MEM32(mouse_object+0x2c))
        hle_fatal("IFC22 初始化对象状态无效");
    fprintf(stderr,"[IFC22] 不提供旧式力反馈设备，Initialize 返回 FALSE\n");
    RET(0,4);
}
static void mouse_destruct(void) {
    /* 这里只销毁基类状态；原版 deleting destructor 负责释放 Guest 堆内存。
     * 不重复释放堆，也不访问不存在的 IFC22 COM 接口。 */
    if (!mouse_object || g_ecx != mouse_object) hle_fatal("IFC22 析构对象无效");
    memset(hle_ptr(mouse_object),0,0x30);
    mouse_object=0;
    fprintf(stderr,"[IFC22] 无设备对象析构完成\n");
    RETV(0);
}
const win32hle_shim fy_ifc_mouse_shims[] = {
    {"??0CImmMouse@@QAE@XZ",mouse_construct},
    {"?Initialize@CImmMouse@@QAEHPAX0KH@Z",mouse_initialize},
    {"??1CImmMouse@@UAE@XZ",mouse_destruct},
    {0,0}
};

/* 在独立回归进程中验证 thiscall 返回值、栈参数及对象边界。
 * 正常启动时由原版真实构造、初始化和删除路径验证派生类释放。 */
int fy_ifc_mouse_test(void) {
    uint32_t mark=hle_scratch_mark(), p=hle_scratch(0x38), self=p+4;
    mach_enter();
    uint32_t old_ecx=g_ecx, args[]={0,0,4,1};
    MEM32(p)=0x12345678; MEM32(p+0x34)=0x87654321;
    g_ecx=self;
    int ok=hle_call_guest(hle_resolve("??0CImmMouse@@QAE@XZ"),0,NULL)==self;
    ok &= MEM32(self+0xc)==2 && !MEM32(self+0x28) && !MEM32(self+0x2c);
    ok &= hle_call_guest(hle_resolve("?Initialize@CImmMouse@@QAEHPAX0KH@Z"),4,args)==0;
    hle_call_guest(hle_resolve("??1CImmMouse@@UAE@XZ"),0,NULL);
    ok &= !mouse_object && MEM32(p)==0x12345678 && MEM32(p+0x34)==0x87654321;
    g_ecx=old_ecx;
    mach_leave();
    hle_scratch_release(mark);
    fprintf(stderr,"[IFC22 Guest ABI] 无力反馈设备生命周期及边界：%s\n",ok?"通过":"失败");
    return !ok;
}
