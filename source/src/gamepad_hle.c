/* SPDX-License-Identifier: GPL-3.0-only */
/* 原版仅枚举 DirectInput 7 游戏控制器。复用上游 COM 对象助手与 SDL3
 * Gamepad 的标准映射，不实现通用 DirectInput 驱动或虚假的物理设备。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "win32hle.h"

#define BAD_PARAM 0x80070057u
#define NO_INTERFACE 0x80004002u
#define UNSUPPORTED 0x80004001u
#define NOT_ACQUIRED 0x8007000cu
#define INPUT_LOST 0x8007001eu
#define NOT_REGISTERED 0x80040154u
#define OUT_OF_MEMORY 0x8007000eu
#define MAX_PADS 8
/* GUID 的第一个 DWORD 保存 SDL 本次连接的实例编号，尾部固定为项目专用命名空间。
 * 实例编号不是持久硬件身份，不得写入用户配置。 */
static const uint8_t guid_tail[12]={0x46,0x59,0x50,0x44,0x9a,0x19,0x53,0x44,0x4c,0x33,0x47,0x50};
static const uint8_t iid_unknown[16]={0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
static const uint8_t iid_di[16]={0x60,0x13,0x52,0x89,0x8a,0xaa,0xcf,0x11,0xbf,0xc7,0x44,0x45,0x53,0x54,0,0};
static const uint8_t iid_device[16]={0x80,0xe6,0x44,0x59,0x2e,0xc9,0xcf,0x11,0xbf,0xc7,0x44,0x45,0x53,0x54,0,0};
static const uint8_t iid_device2[16]={0x82,0xe6,0x44,0x59,0x2e,0xc9,0xcf,0x11,0xbf,0xc7,0x44,0x45,0x53,0x54,0,0};
static uint32_t root_vt, pad_vt;
typedef struct {
    uint32_t guest;
    SDL_Gamepad *pad;
    int32_t min[8], max[8];
    uint32_t dead[8];
    int format, cooperative, acquired;
} Pad;
static Pad pads[MAX_PADS];
static Pad *find_pad(uint32_t self) {
    for (unsigned i=0;i<MAX_PADS;i++) if (pads[i].guest==self && self) return &pads[i];
    hle_fatal("无效游戏控制器对象 %08X",self); return NULL;
}
static int init_input(void) {
    if (SDL_WasInit(SDL_INIT_GAMEPAD)) return 1;
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) { fprintf(stderr,"[手柄] SDL 初始化失败：%s\n",SDL_GetError()); return 0; }
    return 1;
}
static void make_guid(uint8_t *g, SDL_JoystickID id) {
    memcpy(g,&id,4); memcpy(g+4,guid_tail,12);
}
static void qi(int device) {
    const uint8_t *iid=APTR(1); uint32_t *out=APTR(2);
    if (!out) RET(BAD_PARAM,3);
    *out=0;
    if (!iid) RET(BAD_PARAM,3);
    if (!memcmp(iid,iid_unknown,16) || (!device && !memcmp(iid,iid_di,16)) ||
        (device && (!memcmp(iid,iid_device,16)||!memcmp(iid,iid_device2,16)))) {
        *out=A32(0); ++MEM32(A32(0)+4); RET(0,3);
    }
    RET(NO_INTERFACE,3);
}
static void root_qi(void) { qi(0); }
static void pad_qi(void) { qi(1); }
static void pad_release(void) {
    Pad *p=find_pad(A32(0)); uint32_t refs=--MEM32(p->guest+4);
    if (!refs) { SDL_CloseGamepad(p->pad); hle_com_free(p->guest); memset(p,0,sizeof(*p)); }
    RET(refs,1);
}
/* 枚举实际已连接且 SDL 有标准映射的设备。无设备是正常结果，初始化失败则返回错误。
 * DIDEVICEINSTANCEA (DX7) 580 字节；原版在 00412230 读取实例 GUID。 */
static void root_enum(void) {
    uint32_t type=A32(1), cb=A32(2), ctx=A32(3), flags=A32(4);
    if (!cb || (flags&~1u)) RET(BAD_PARAM,5);
    if (type!=4) RET(UNSUPPORTED,5);
    /* 桌面模式由宿主合并键盘与手柄输入，同一物理设备只分派一次。
     * 离屏运行及 ABI 自检仍通过原版 DirectInput 格式枚举设备。 */
    extern SDL_Window *fy_desktop_window(void);
    if (fy_desktop_window()) RET(0,5);
    SDL_UpdateGamepads(); int count=0; SDL_JoystickID *ids=SDL_GetGamepads(&count);
    if (!ids) { fprintf(stderr,"[手柄] 枚举失败：%s\n",SDL_GetError()); RET(UNSUPPORTED,5); }
    fprintf(stderr,"[手柄] SDL3 已连接标准手柄=%d\n",count);
    uint32_t mark=hle_scratch_mark(), va=hle_scratch(580);
    for (int i=0;i<count;i++) {
        uint8_t *d=hle_ptr(va); memset(d,0,580); MEM32(va)=580;
        make_guid(d+4,ids[i]); SDL_GUID product=SDL_GetGamepadGUIDForID(ids[i]); memcpy(d+20,product.data,16);
        MEM32(va+36)=0x104; /* DIDEVTYPE_JOYSTICK / TRADITIONAL */
        /* 不把 SDL UTF-8 名称误当 CP950；Guest 仅使用 ASCII 诊断名称，宿主保留真实名称。 */
        snprintf((char*)d+40,260,"SDL Gamepad %u",ids[i]); snprintf((char*)d+300,260,"SDL Gamepad");
        const char *name=SDL_GetGamepadNameForID(ids[i]);
        fprintf(stderr,"[手柄] 实例=%u 名称=%s\n",ids[i],name?name:"(未知)");
        uint32_t args[]={va,ctx}; if (!hle_call_guest(cb,2,args)) break;
    }
    hle_scratch_release(mark); SDL_free(ids); RET(0,5);
}
static void root_create(void) {
    const uint8_t *g=APTR(1); uint32_t *out=APTR(2); SDL_JoystickID id=0;
    if (!out) RET(BAD_PARAM,4);
    *out=0;
    if (!g || A32(3)) RET(BAD_PARAM,4);
    if (memcmp(g+4,guid_tail,12)) RET(NOT_REGISTERED,4);
    memcpy(&id,g,4);
    unsigned i; for (i=0;i<MAX_PADS && pads[i].guest;i++);
    if (i==MAX_PADS) RET(OUT_OF_MEMORY,4);
    SDL_Gamepad *gp=SDL_OpenGamepad(id); if (!gp) RET(NOT_REGISTERED,4);
    Pad *p=&pads[i]; memset(p,0,sizeof(*p)); p->pad=gp;
    p->guest=hle_com_new(pad_vt,8);
    for (unsigned j=0;j<8;j++) { p->min[j]=-1000; p->max[j]=1000; }
    *out=p->guest; RET(0,4);
}
/* 只接收已经从原版确认的 DIJOYSTATE 布局：8轴、4 POV、32按钮。
 * DIOBJECTDATAFORMAT 每条16字节，检查偏移与类型，避免误认其它布局。 */
static void pad_format(void) {
    Pad *p=find_pad(A32(0)); const uint32_t *f=APTR(1);
    if (p->acquired || !f || f[0]!=24 || f[1]!=16 || f[2]!=1 || f[3]!=80 || f[4]!=44 || !f[5]) RET(BAD_PARAM,2);
    const uint32_t *o=hle_ptr(f[5]);
    for (unsigned i=0;i<44;i++) {
        unsigned off=i<12?i*4:i+36, type=i<8?3:i<12?0x10:0x0c;
        if (o[i*4+1]!=off || (o[i*4+2]&0xff)!=type) RET(BAD_PARAM,2);
    }
    p->format=1; fprintf(stderr,"[手柄] 已确认原版 DIJOYSTATE 80 字节布局\n"); RET(0,2);
}
static void pad_coop(void) {
    Pad *p=find_pad(A32(0));
    if (!A32(1) || A32(2)!=6) RET(BAD_PARAM,3);
    /* 原版非独占、前台请求；当前无界面诊断尚未接入焦点变化。 */
    p->cooperative=1; RET(0,3);
}
static void pad_property(void) {
    Pad *p=find_pad(A32(0)); const uint32_t *h=APTR(2); uint32_t prop=A32(1);
    if (!h || h[1]!=16 || p->acquired) RET(BAD_PARAM,3);
    unsigned first=0,last=8;
    if (h[3]==1 && h[2]<32 && h[2]%4==0) first=h[2]/4,last=first+1;
    else if (h[3]!=0 || h[2]) RET(BAD_PARAM,3);
    if (prop==4 && h[0]==24) {
        int32_t lo=(int32_t)h[4],hi=(int32_t)h[5]; if (lo>=hi) RET(BAD_PARAM,3);
        for (unsigned i=first;i<last;i++) p->min[i]=lo,p->max[i]=hi;
    } else if (prop==5 && h[0]==20 && h[4]<=10000) {
        for (unsigned i=first;i<last;i++) p->dead[i]=h[4];
    } else RET(UNSUPPORTED,3);
    RET(0,3);
}
static void pad_acquire(void) {
    Pad *p=find_pad(A32(0)); if (!p->format || !p->cooperative) RET(BAD_PARAM,1);
    if (!SDL_GamepadConnected(p->pad)) RET(INPUT_LOST,1);
    if (p->acquired) RET(1,1);
    p->acquired=1; RET(0,1);
}
static void pad_unacquire(void) {
    Pad *p=find_pad(A32(0)); if (!p->acquired) RET(1,1);
    p->acquired=0; RET(0,1);
}
static void pad_poll(void) {
    Pad *p=find_pad(A32(0)); if (!p->acquired) RET(NOT_ACQUIRED,1);
    SDL_UpdateGamepads(); RET(SDL_GamepadConnected(p->pad)?0:INPUT_LOST,1);
}
/* 死区按单轴应用；两侧分段缩放保证 -32768、0、32767 对应最小、中点、最大。
 * 64位中间量防止用户范围为完整 int32 时发生溢出。 */
static int32_t axis_value(const Pad *p,unsigned n,int raw) {
    int64_t mid=((int64_t)p->min[n]+p->max[n])/2;
    int limit=raw<0?32768:32767, mag=raw<0?-raw:raw, dz=limit*(int64_t)p->dead[n]/10000;
    if (mag<=dz || dz==limit) return (int32_t)mid;
    int64_t span=raw<0?mid-p->min[n]:(int64_t)p->max[n]-mid;
    int64_t delta=span*(mag-dz)/(limit-dz); return (int32_t)(raw<0?mid-delta:mid+delta);
}
static void pad_state(void) {
    Pad *p=find_pad(A32(0)); uint8_t *out=APTR(2);
    if (A32(1)!=80 || !out) RET(BAD_PARAM,3);
    if (!p->acquired) RET(NOT_ACQUIRED,3);
    SDL_UpdateGamepads(); if (!SDL_GamepadConnected(p->pad)) RET(INPUT_LOST,3);
    /* 保持原版 X/Y 为左摇杆；Rx/Ry 为右摇杆；Z/Rz 为两个扳机。
     * 其它轴默认居中。后续按游戏映射和用户配置扩展，不依赖厂商编号。 */
    const SDL_GamepadAxis map[]={SDL_GAMEPAD_AXIS_LEFTX,SDL_GAMEPAD_AXIS_LEFTY,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
        SDL_GAMEPAD_AXIS_RIGHTX,SDL_GAMEPAD_AXIS_RIGHTY,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER};
    memset(out,0,80);
    for (unsigned i=0;i<8;i++) {
        int raw=i<6?SDL_GetGamepadAxis(p->pad,map[i]):0;
        if (i==2 || i==5) raw=(int)((int64_t)raw*65535/32767)-32768;
        int32_t v=axis_value(p,i,raw); memcpy(out+i*4,&v,4);
    }
    /* POV 单位为百分之一度，未按方向键时为 -1。其余 POV 不存在。 */
    int x=(int)SDL_GetGamepadButton(p->pad,SDL_GAMEPAD_BUTTON_DPAD_RIGHT)-(int)SDL_GetGamepadButton(p->pad,SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    int y=(int)SDL_GetGamepadButton(p->pad,SDL_GAMEPAD_BUTTON_DPAD_DOWN)-(int)SDL_GetGamepadButton(p->pad,SDL_GAMEPAD_BUTTON_DPAD_UP);
    uint32_t pov=y<0?(x<0?31500:x>0?4500:0):y>0?(x<0?22500:x>0?13500:18000):x<0?27000:x>0?9000:UINT32_MAX;
    uint32_t hats[]={pov,UINT32_MAX,UINT32_MAX,UINT32_MAX}; memcpy(out+32,hats,16);
    for (unsigned i=0;i<32 && i<SDL_GAMEPAD_BUTTON_COUNT;i++) out[48+i]=SDL_GetGamepadButton(p->pad,(SDL_GamepadButton)i)?0x80:0;
    RET(0,3);
}
/* 未恢复的虚表槽明确停止，而不是默认返回成功。对应实际 DirectInput7 使用的 Device2A 槽位。 */
static void not_impl(void) { hle_fatal("游戏控制器调用尚未实现的虚表槽"); }
static void root_init(void) {
    uint32_t *out=APTR(2); if (!out) RET(BAD_PARAM,4);
    *out=0; if (A32(1)!=0x700 || A32(3)) RET(BAD_PARAM,4);
    if (!init_input()) RET(UNSUPPORTED,4);
    if (!root_vt) {
        static const win32hle_shim r[]={
            {"FY.DI.QueryInterface",root_qi},{"FY.DI.AddRef",hle_com_AddRef},{"FY.DI.Release",hle_com_Release},
            {"FY.DI.CreateDevice",root_create},{"FY.DI.EnumDevices",root_enum}, {"FY.DI.Unsupported",not_impl},
            {"FY.DI.Unsupported",not_impl},{"FY.DI.Unsupported",not_impl},{0,0}};
        static const win32hle_shim d[]={
            {"FY.Pad.QueryInterface",pad_qi},{"FY.Pad.AddRef",hle_com_AddRef},{"FY.Pad.Release",pad_release},
            {"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},
            {"FY.Pad.SetProperty",pad_property},{"FY.Pad.Acquire",pad_acquire},{"FY.Pad.Unacquire",pad_unacquire},
            {"FY.Pad.GetDeviceState",pad_state},{"FY.Pad.Unsupported",not_impl},{"FY.Pad.SetDataFormat",pad_format},
            {"FY.Pad.Unsupported",not_impl},{"FY.Pad.SetCooperativeLevel",pad_coop},{"FY.Pad.Unsupported",not_impl},
            {"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},
            {"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},
            {"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},{"FY.Pad.Unsupported",not_impl},
            {"FY.Pad.Unsupported",not_impl},{"FY.Pad.Poll",pad_poll},{"FY.Pad.Unsupported",not_impl},{0,0}};
        root_vt=hle_com_vtable(r); pad_vt=hle_com_vtable(d);
    }
    *out=hle_com_new(root_vt,8); RET(0,4);
}
const win32hle_shim fy_gamepad_shims[]={{"DirectInputCreateA",root_init},{0,0}};

/* 独立回归使用 SDL 提供的虚拟控制器接口，不将虚拟设备注入正常游戏启动。
 * 通过 Guest 虚表调用验证与真实手柄同一条枚举、打开、轴、按钮和释放路径。 */
static SDL_JoystickID test_id;
static void test_enum_cb(void) {
    uint32_t d=A32(0),dst=A32(1);
    if (MEM32(d+4)==test_id && !memcmp(hle_ptr(d+8),guid_tail,12)) {
        memcpy(hle_ptr(dst),hle_ptr(d+4),16); RET(0,2);
    }
    RET(1,2);
}
static uint32_t test_vcall(uint32_t obj,unsigned slot,int n,const uint32_t *args) {
    uint32_t a[6]={obj}; for (int i=0;i<n;i++) a[i+1]=args[i];
    return hle_call_guest(MEM32(MEM32(obj)+slot*4),n+1,a);
}
/* 显式诊断入口可让原版自身的枚举回调看见 SDL 虚拟设备。正常启动不调用。 */
SDL_JoystickID fy_gamepad_attach_test(void) {
    if (!init_input()) return 0;
    SDL_VirtualJoystickDesc desc; SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD; desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    /* 使用标准映射的前15键，包括方向键；不依赖外部硬件。 */
    desc.nbuttons=15; desc.button_mask=(1u<<15)-1; desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
    desc.name="FongYung Virtual Test Pad";
    return SDL_AttachVirtualJoystick(&desc);
}
int fy_gamepad_test(void) {
    test_id=fy_gamepad_attach_test(); if (!test_id) return 1;
    SDL_Joystick *joy=SDL_OpenJoystick(test_id);
    if (!joy) { SDL_DetachVirtualJoystick(test_id); return 1; }
    uint8_t *buf=hle_alloc(256); uint32_t b=hle_va(buf), root=0, dev=0;
    uint32_t init[]={0,0x700,b,0};
    int ok=hle_call_guest(hle_resolve("DirectInputCreateA"),4,init)==0 && MEM32(b);
    root=MEM32(b);
    static const win32hle_shim cb[]={{"FY.Pad.TestEnum",test_enum_cb},{0,0}}; win32hle_register(cb);
    if (ok) {
        uint32_t e[]={4,hle_resolve("FY.Pad.TestEnum"),b+16,1};
        ok=test_vcall(root,4,4,e)==0 && MEM32(b+16)==test_id;
    }
    if (ok) {
        uint32_t c[]={b+16,b+4,0}; ok=test_vcall(root,3,3,c)==0 && MEM32(b+4); dev=MEM32(b+4);
    }
    if (ok) {
        /* 使用实际原版 PE 中的 DIDATAFORMAT，不复制到发行包。 */
        uint32_t format=0x4cb378, coop[]={0x0dc50001,6};
        ok=test_vcall(dev,11,1,&format)==0 && test_vcall(dev,13,2,coop)==0;
        /* 未知完整 IID 必须失败且清空输出，不能仅比较 GUID 第一项。 */
        memset(buf+64,0x5a,16); MEM32(b+8)=0xcccccccc;
        uint32_t qi_args[]={b+64,b+8};
        ok &= test_vcall(dev,0,2,qi_args)==NO_INTERFACE && !MEM32(b+8);
        memcpy(buf+64,iid_device2,16);
        ok &= test_vcall(dev,0,2,qi_args)==0 && MEM32(b+8)==dev && test_vcall(dev,2,0,NULL)==1;
        uint32_t *prop=(uint32_t*)(buf+32); prop[0]=24;prop[1]=16;prop[2]=0;prop[3]=1;prop[4]=(uint32_t)-1000;prop[5]=1000;
        uint32_t a[]={4,b+32}; ok &= test_vcall(dev,6,2,a)==0;
        prop[0]=20;prop[4]=5000; a[0]=5; ok &= test_vcall(dev,6,2,a)==0;
        uint32_t state[]={80,b+80};
        ok &= test_vcall(dev,9,2,state)==NOT_ACQUIRED && test_vcall(dev,7,0,NULL)==0;
        ok &= SDL_SetJoystickVirtualAxis(joy,SDL_GAMEPAD_AXIS_LEFTX,-32768);
        ok &= SDL_SetJoystickVirtualAxis(joy,SDL_GAMEPAD_AXIS_LEFTY,32767);
        ok &= SDL_SetJoystickVirtualButton(joy,SDL_GAMEPAD_BUTTON_SOUTH,true);
        ok &= SDL_SetJoystickVirtualButton(joy,SDL_GAMEPAD_BUTTON_DPAD_UP,true);
        ok &= SDL_SetJoystickVirtualButton(joy,SDL_GAMEPAD_BUTTON_DPAD_RIGHT,true);
        memset(buf+80,0xcc,81);
        ok &= test_vcall(dev,25,0,NULL)==0 && test_vcall(dev,9,2,state)==0;
        ok &= (int32_t)MEM32(b+80)==-1000 && (int32_t)MEM32(b+84)==1000 && MEM32(b+112)==4500 && buf[128]==0x80 && buf[160]==0xcc;
        fprintf(stderr,"[手柄 Guest ABI] X=%d Y=%d POV=%u 按钮0=%02X\n",(int32_t)MEM32(b+80),(int32_t)MEM32(b+84),MEM32(b+112),buf[128]);
        ok &= SDL_SetJoystickVirtualAxis(joy,SDL_GAMEPAD_AXIS_LEFTX,8000);
        ok &= SDL_SetJoystickVirtualButton(joy,SDL_GAMEPAD_BUTTON_SOUTH,false);
        ok &= test_vcall(dev,9,2,state)==0 && MEM32(b+80)==0 && !buf[128];
        ok &= test_vcall(dev,8,0,NULL)==0 && test_vcall(dev,9,2,state)==NOT_ACQUIRED;
        ok &= test_vcall(dev,7,0,NULL)==0;
        ok &= SDL_DetachVirtualJoystick(test_id);
        ok &= test_vcall(dev,25,0,NULL)==INPUT_LOST;
    } else SDL_DetachVirtualJoystick(test_id);
    if (dev) ok &= test_vcall(dev,2,0,NULL)==0;
    if (root) ok &= test_vcall(root,2,0,NULL)==0;
    SDL_CloseJoystick(joy); hle_free(buf); test_id=0;
    fprintf(stderr,"[手柄 Guest ABI] SDL3 虚拟设备、轴、死区、POV、按键、断开、生命周期 %s\n",ok?"通过":"失败");
    return !ok;
}
