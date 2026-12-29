/* SPDX-License-Identifier: GPL-3.0-only */
/* 仅恢复游戏调用的 WinMM 应用内音量控制，不改变系统音量。
 * 原版通过两个来源的16位音量读写 CD 音乐与 WAV 音效。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <pthread.h>
#define STB_VORBIS_NO_PUSHDATA_API
#include "stb_vorbis.c"
#include "win32hle.h"

#define MIXER_VOLUME 0x50030001u
#define LINE_CD 0x1005u
#define LINE_WAVE 0x1008u
/* 两个控制值独立。音乐与音效独立设置增益。 */
static uint32_t levels[2]={65535,65535};
float fy_music_gain(void) { return (float)levels[0]/65535.0f; }
static void music_volume(float value);
static void mixer_count(void) { RET(1,0); }
static void mixer_line(void) {
    uint32_t *line=APTR(1);
    /* MIXERLINEA32：168 字节。只支持按组件类型查询虚拟设备0。 */
    if (A32(0) || A32(2)!=3 || !line || line[0]!=168) RET(11,3);
    uint32_t type=line[6];
    if (type!=LINE_CD && type!=LINE_WAVE) RET(1024,3);
    memset(line,0,168); line[0]=168; line[3]=type; line[4]=0x80000001u;
    line[6]=type; line[7]=2; line[9]=1;
    const char *name=type==LINE_CD?"CD audio":"Wave audio";
    memcpy((char*)line+40,name,strlen(name)+1);
    memcpy((char*)line+56,name,strlen(name)+1);
    RET(0,3);
}
static void mixer_controls(void) {
    uint32_t *desc=APTR(1);
    /* MIXERLINECONTROLSA32：只处理原版实际请求的单一音量控制。 */
    if (A32(0) || A32(2)!=2 || !desc || desc[0]!=24 || desc[2]!=MIXER_VOLUME || desc[3]!=1 || desc[4]!=148 || !desc[5]) RET(11,3);
    uint32_t line=desc[1];
    if (line!=LINE_CD && line!=LINE_WAVE) RET(1024,3);
    uint32_t *ctrl=hle_ptr(desc[5]);
    memset(ctrl,0,148); ctrl[0]=148; ctrl[1]=line; ctrl[2]=MIXER_VOLUME; ctrl[3]=1; /* UNIFORM */
    memcpy((char*)ctrl+20,"Volume",7); memcpy((char*)ctrl+36,"Volume",7);
    ctrl[25]=0; ctrl[26]=65535; ctrl[31]=65536;
    RET(0,3);
}
static void mixer_details(int write) {
    uint32_t *desc=APTR(1);
    if (A32(0) || A32(2) || !desc || desc[0]!=24 || desc[2]!=1 || desc[3] || desc[4]!=4 || !desc[5]) RET(11,3);
    uint32_t id=desc[1];
    if (id!=LINE_CD && id!=LINE_WAVE) RET(1025,3);
    unsigned i=id==LINE_WAVE;
    uint32_t *value=hle_ptr(desc[5]);
    if (write) {
        if (*value>65535) RET(1026,3);
        levels[i]=*value;
        /* 音效增益真实作用于混音输出；音乐增益由播放回调读取。 */
        if (i) hle_dsound_set_master((float)*value/65535.0f);
        else music_volume(fy_music_gain());
    } else *value=levels[i];
    fprintf(stderr,"[应用音量] %s %s=%u\n",i?"WAV":"CD",write?"设置":"读取",levels[i]);
    RET(0,3);
}
static void mixer_get(void) { mixer_details(0); }
static void mixer_set(void) { mixer_details(1); }
/* 音轨号与原始光盘一致。通过同一个混音回调输出，无需另开设备。
 * 只有音频线程读取解码器；主线程准备好新音轨后一次换入。 */
static pthread_mutex_t music_lock=PTHREAD_MUTEX_INITIALIZER;
static stb_vorbis *song;
static unsigned remaining;
static bool paused;
static float gain=1.0f;

static void music_volume(float value) {
    pthread_mutex_lock(&music_lock);
    gain=value;
    pthread_mutex_unlock(&music_lock);
}

static void change_song(stb_vorbis *next,unsigned frames) {
    pthread_mutex_lock(&music_lock);
    stb_vorbis *old=song;
    song=next;
    remaining=frames;
    paused=false;
    pthread_mutex_unlock(&music_lock);
    if (old) stb_vorbis_close(old);
}

void fy_music_mix(int16_t *pcm,int samples) {
    /* 请求上限等于 SDL 回调的单块容量。最后一个块只混入实际解出的样本。 */
    int16_t music[2048];
    pthread_mutex_lock(&music_lock);
    if (song && remaining && !paused) {
        unsigned frames=(unsigned)samples/2;
        if (frames>remaining) frames=remaining;
        int n=stb_vorbis_get_samples_short_interleaved(song,2,music,2*frames);
        remaining=n?remaining-n:0;
        for (int i=0;i<2*n;i++) {
            int value=pcm[i]+(int)(music[i]*gain);
            pcm[i]=(int16_t)(value>32767?32767:value< -32768?-32768:value);
        }
    }
    pthread_mutex_unlock(&music_lock);
}

/* 文件验证与打开在游戏线程执行，不把解码器指针写入原版 32 位内存。 */
static stb_vorbis *open_track(unsigned track) {
    if (track<2 || track>29) return NULL;
    char path[32];
    snprintf(path,sizeof(path),"music/Track%02u.ogg",track);
    int error;
    stb_vorbis *v=stb_vorbis_open_filename(path,&error,NULL);
    if (!v) {
        fprintf(stderr,"[音乐] 无法打开 %s 错误=%d\n",path,error);
        return NULL;
    }
    stb_vorbis_info info=stb_vorbis_get_info(v);
    if (info.channels!=2 || info.sample_rate!=44100) {
        fprintf(stderr,"[音乐] %s 需要 44100 Hz 双声道 Vorbis\n",path);
        stb_vorbis_close(v);
        return NULL;
    }
    return v;
}

/* TMSF 低字节是轨号，接着是分、秒和每秒 75 帧的 CD 帧号。 */
static unsigned track_frame(uint32_t t) {
    return (((t>>8)&255)*60+((t>>16)&255))*44100+(t>>24)*588;
}

#define MUSIC_ID 1u
#define MCIERR_DEVICE_NOT_INSTALLED 306u
static bool opened;
static void music_devices(void) { RET(1,0); }
static void music_caps(void) {
    /* AUXCAPSA 的技术类型位于第 40 字节，1 表示 CD 音乐。 */
    if (A32(0) || !A32(1) || A32(2)!=48) RET(11,3);
    uint8_t *caps=APTR(1);
    memset(caps,0,48);
    memcpy(caps+8,"OGG music",10);
    caps[40]=1;
    RET(0,3);
}

static void mci_command(void) {
    uint32_t *p=APTR(3);
    uint32_t flags=A32(2),cmd=A32(1);
    if (!A32(0) && cmd==0x803 && (flags==0x2102 || flags==0x2302) &&
        p && p[2] && !strcmp(hle_ptr(p[2]),"cdaudio")) {
        /* 无音轨时保留原版无设备路径，允许游戏静音继续。 */
        p[1]=0;
        stb_vorbis *test=open_track(2);
        if (!test) RET(MCIERR_DEVICE_NOT_INSTALLED,4);
        stb_vorbis_close(test);
        opened=true;
        p[1]=MUSIC_ID;
        RET(0,4);
    }
    if (!opened || A32(0)!=MUSIC_ID) RET(MCIERR_DEVICE_NOT_INSTALLED,4);
    if (cmd==0x80d && p && p[1]==10) RET(0,4);
    if (cmd==0x814 && p && p[2]==1 && (flags&0x10)) {
        /* 原版先查询指定轨的长度，用返回的分秒帧组合播放终点。 */
        stb_vorbis *v=open_track(p[3]);
        if (!v) RET(MCIERR_DEVICE_NOT_INSTALLED,4);
        unsigned ticks=stb_vorbis_stream_length_in_samples(v)/588;
        stb_vorbis_close(v);
        p[1]=ticks/4500 | ((ticks/75%60)<<8) | ((ticks%75)<<16);
        RET(0,4);
    }
    if (cmd==0x806 && p && (flags&4)) {
        unsigned track=p[1]&255;
        stb_vorbis *v=open_track(track);
        if (!v) RET(MCIERR_DEVICE_NOT_INSTALLED,4);
        unsigned length=stb_vorbis_stream_length_in_samples(v);
        unsigned start=track_frame(p[1]),end=length;
        if ((flags&8) && (p[2]&255)==track && track_frame(p[2])<length) end=track_frame(p[2]);
        if (end<=start || !stb_vorbis_seek(v,start)) {
            stb_vorbis_close(v);
            RET(MCIERR_DEVICE_NOT_INSTALLED,4);
        }
        change_song(v,end-start);
        fprintf(stderr,"[音乐] Track%02u.ogg 起始=%u 结束=%u 音量=%.3f\n",track,start,end,fy_music_gain());
        RET(0,4);
    }
    if (cmd==0x808 || cmd==0x804) {
        change_song(NULL,0);
        if (cmd==0x804) opened=false;
        RET(0,4);
    }
    /* 原版定时器查询是否停止，并自行决定循环，宿主不强行单曲循环。 */
    if ((cmd==0x814 && p && p[2]==4) || cmd==0x809 || cmd==0x855) {
        pthread_mutex_lock(&music_lock);
        if (cmd==0x814) p[1]=!remaining?0x20d:paused?0x211:0x20e;
        else paused=cmd==0x809;
        pthread_mutex_unlock(&music_lock);
        RET(0,4);
    }
    hle_fatal("MCI 尚未支持 device=%u cmd=%04X flags=%08X",A32(0),cmd,flags);
}
static void mci_error_string(void) {
    char *out=APTR(1); uint32_t len=A32(2);
    if (A32(0)!=MCIERR_DEVICE_NOT_INSTALLED || !out || !len) RET(0,3);
    /* 诊断文本使用 ASCII，不破坏原版 ANSI/CP950 缓冲区。 */
    snprintf(out,len,"The specified device is not installed."); RET(1,3);
}
/* 测试错误返回、输出设备号与有界错误字符串，不创建任何播放对象。 */
int fy_mci_test(void) {
    uint32_t *p=hle_alloc(64); uint32_t v=hle_va(p),name=hle_guest_strdup("cdaudio");
    p[1]=0xdeadbeef; p[2]=name;
    uint32_t args[]={0,0x803,0x2102,v},err[]={MCIERR_DEVICE_NOT_INSTALLED,v+32,8};
    /* 显式音乐自检在资产目录执行，由测试直接拉取 PCM，不依赖声卡时钟。 */
    if (getenv("FY_TEST_MUSIC")) {
        int ok=hle_call_guest(hle_resolve("mciSendCommandA"),4,args)==0;
        args[0]=p[1];
        int16_t pcm[2048];
        /* 每轨读取开头，暂停期间游标不能变化，然后用短片段测试结束状态。 */
        for (unsigned i=2;ok && i<=29;i++) {
            p[2]=1; p[3]=i; args[1]=0x814; args[2]=0x112;
            ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args) && p[1];
            uint32_t length=p[1];
            args[1]=0x806; args[2]=13; p[1]=i; p[2]=i|(length<<8);
            ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args);
            unsigned before=remaining;
            args[1]=0x809; args[2]=0;
            ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args);
            memset(pcm,0,sizeof(pcm)); fy_music_mix(pcm,2048);
            ok &= remaining==before;
            args[1]=0x855;
            ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args);
            fy_music_mix(pcm,2048);
            ok &= remaining<before;
            /* 限定一次播放为一个 CD 帧，验证混音结束后原版可以查询停止状态。 */
            args[1]=0x806; args[2]=13; p[1]=i; p[2]=i|(1u<<24);
            ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args);
            fy_music_mix(pcm,2048);
            args[1]=0x814; args[2]=0x102; p[2]=4;
            ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args) && p[1]==0x20d;
        }
        args[1]=0x804; args[2]=0;
        ok &= !hle_call_guest(hle_resolve("mciSendCommandA"),4,args);
        fprintf(stderr,"[音乐回归] 28 轨及暂停、恢复、结束、关闭：%s\n",ok?"通过":"失败");
        hle_free(hle_ptr(name)); hle_free(p);
        return !ok;
    }
    int ok=hle_call_guest(hle_resolve("mciSendCommandA"),4,args)==MCIERR_DEVICE_NOT_INSTALLED && p[1]==0;
    /* 显式盘符打开同样必须返回设备不存在，并清空设备号。 */
    uint32_t drive=hle_guest_strdup("C:");
    p[1]=0xdeadbeef; p[3]=drive; args[2]=0x2302;
    ok &= hle_call_guest(hle_resolve("mciSendCommandA"),4,args)==MCIERR_DEVICE_NOT_INSTALLED && p[1]==0;
    hle_free(hle_ptr(drive));
    MEM8(v+40)=0x5a;
    ok &= hle_call_guest(hle_resolve("mciGetErrorStringA"),3,err)==1 && !MEM8(v+39) && MEM8(v+40)==0x5a;
    hle_free(hle_ptr(name)); hle_free(p); fprintf(stderr,"[MCI 无设备 ABI] %s\n",ok?"通过":"失败"); return !ok;
}
const win32hle_shim fy_mixer_shims[]={
    {"waveOutGetNumDevs",music_devices},{"auxGetNumDevs",music_devices},{"auxGetDevCapsA",music_caps},
    {"mciSendCommandA",mci_command},{"mciGetErrorStringA",mci_error_string},
    {"mixerGetNumDevs",mixer_count},{"mixerGetLineInfoA",mixer_line},
    {"mixerGetLineControlsA",mixer_controls},{"mixerGetControlDetailsA",mixer_get},
    {"mixerSetControlDetails",mixer_set},{0,0}
};
