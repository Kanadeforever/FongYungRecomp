/* SPDX-License-Identifier: GPL-3.0-only */
/* 通过与游戏相同的 Guest 虚表调用测试音频对象和真实 PCM 混音。
 * 测试数据由程序生成，不读取或分发原版音频。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "win32hle.h"
extern int fy_audio_pause(void), fy_audio_resume(void);
extern void fy_audio_mix_test(int16_t *pcm,int bytes);
extern unsigned fy_audio_callback_count(void),fy_audio_error_count(void);
/* 参数数组的第一个值为32位对象地址，真实虚表中保存宿主分派地址。 */
static uint32_t vc(unsigned slot,unsigned count,uint32_t *args) {
    return hle_call_guest(MEM32(MEM32(args[0])+slot*4),count,args);
}
#define CHECK(condition) do { if (!(condition)) { fprintf(stderr,"[音频回归] 失败 行=%d\n",__LINE__); return 1; } } while (0)
int fy_audio_test(void) {
    uint32_t mark=hle_scratch_mark(), out=hle_scratch(4), fmt=hle_scratch(20), desc=hle_scratch(36), lock=hle_scratch(16);
    /* 打开 SDL3 音频设备后暂停真实线程，确定性检查同一个混音函数的输出。 */
    uint32_t create[]={0,out,0};
    CHECK(!hle_call_guest(hle_resolve("dsound.dll#1"),3,create) && MEM32(out));
    uint32_t ds=MEM32(out);
    CHECK(fy_audio_pause());
    /* 44100 Hz 单声道 PCM16；以固定波形检查左右声道及音量。 */
    MEM16(fmt)=1; MEM16(fmt+2)=1; MEM32(fmt+4)=44100; MEM32(fmt+8)=88200; MEM16(fmt+12)=2; MEM16(fmt+14)=16;
    MEM32(desc)=36; MEM32(desc+4)=0xe0; MEM32(desc+8)=16; MEM32(desc+16)=fmt;
    uint32_t make[]={ds,desc,out,0}; CHECK(!vc(3,4,make) && MEM32(out));
    uint32_t buf=MEM32(out);
    /* 不支持的 GUID 必须返回 E_NOINTERFACE，不允许用错误虚表继续。 */
    uint32_t iid=hle_scratch(16); MEM32(iid)=0x12345678;
    uint32_t qi[]={buf,iid,out}; CHECK(vc(0,3,qi)==0x80004002u && MEM32(out)==0);
    uint32_t l[]={buf,12,8,lock,lock+4,lock+8,lock+12,0};
    /* 跨缓冲末尾的锁定必须返回两个区域，并拒绝重复锁定。 */
    CHECK(!vc(11,8,l) && MEM32(lock+4)==4 && MEM32(lock+12)==4);
    CHECK(vc(11,8,l)!=0);
    uint32_t u[]={buf,MEM32(lock),MEM32(lock+4),MEM32(lock+8),MEM32(lock+12)};
    MEM16(u[1])=1234; MEM16(u[1]+2)=5678; MEM16(u[3])=9000; MEM16(u[3]+2)=10000;
    CHECK(!vc(19,5,u)); CHECK(vc(19,5,u)!=0);
    /* 整个缓冲写入常量，提交后 Guest 与混音线程使用独立快照。 */
    l[1]=0; l[2]=16; CHECK(!vc(11,8,l));
    uint32_t data=MEM32(lock); for (unsigned i=0;i<8;i++) MEM16(data+2*i)=16384;
    u[1]=data;u[2]=16;u[3]=0;u[4]=0; CHECK(!vc(19,5,u));
    uint32_t play[]={buf,0,0,1}; CHECK(!vc(12,4,play));
    int16_t pcm[8]={0}; fy_audio_mix_test(pcm,sizeof pcm);
    for (unsigned i=0;i<8;i++) CHECK(pcm[i]==16383);
    /* 真实应用音量控制与上游软件混音相连，CD 音量与 WAV 独立。 */
    uint32_t details=hle_scratch(24), value=hle_scratch(4);
    MEM32(details)=24; MEM32(details+4)=0x1008; MEM32(details+8)=1; MEM32(details+16)=4; MEM32(details+20)=value;
    uint32_t mix[]={0,details,0}; MEM32(value)=32768;
    CHECK(!hle_call_guest(hle_resolve("mixerSetControlDetails"),3,mix));
    fy_audio_mix_test(pcm,sizeof pcm); for (unsigned i=0;i<8;i++) CHECK(pcm[i]==8191 || pcm[i]==8192);
    MEM32(details+4)=0x1005; CHECK(!hle_call_guest(hle_resolve("mixerGetControlDetailsA"),3,mix) && MEM32(value)==65535);
    MEM32(details+4)=0x1008; MEM32(value)=65535; CHECK(!hle_call_guest(hle_resolve("mixerSetControlDetails"),3,mix));
    /* 实际 SDL 回调必须持续获取 PCM，而不仅是人工调用混音函数。 */
    unsigned before=fy_audio_callback_count(); CHECK(fy_audio_resume());
    for (unsigned i=0;i<50 && fy_audio_callback_count()==before;i++) SDL_Delay(10);
    CHECK(fy_audio_pause() && fy_audio_callback_count()>before && fy_audio_error_count()==0);
    uint32_t arg[]={buf}; CHECK(!vc(18,1,arg));
    fy_audio_mix_test(pcm,sizeof pcm); for (unsigned i=0;i<8;i++) CHECK(pcm[i]==0);
    CHECK(!vc(2,1,arg)); arg[0]=ds; CHECK(!vc(2,1,arg));
    hle_scratch_release(mark);
    fprintf(stderr,"[音频 Guest ABI] PCM 快照、环形锁定、音量隔离、实际 SDL 回调与生命周期通过 callbacks=%u\n",fy_audio_callback_count());
    return 0;
}
