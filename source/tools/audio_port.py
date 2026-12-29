# SPDX-License-Identifier: GPL-3.0-only
"""在隔离构建目录中将固定 pcrecomp 音频模块接到 SDL3。"""
from pathlib import Path


def prepare_audio(hle: Path):
    # 保留上游源文件和许可证。仅修改本地派生副本，匹配失败立即停止。
    src = (hle / 'dsound.c').read_text(encoding='utf-8')

    def replace(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise ValueError('固定音频源码补丁匹配失败：' + old[:70])
        src = src.replace(old, new)

    replace('#include <SDL2/SDL.h>', '#include <SDL3/SDL.h>\n#include <stdatomic.h>')
    replace('static SDL_AudioDeviceID g_dev;', 'static SDL_AudioStream *g_stream_device;\nstatic _Atomic unsigned g_audio_callbacks, g_audio_errors;')
    # SDL3 由音频流获取回调请求 PCM，复用上游混音器而非另写一套。
    # 删除仅用于浏览器/SDL2 的设备打开分支，宿主统一使用 SDL3。
    start = src.index('#ifdef __EMSCRIPTEN__')
    end = src.index('/* The play cursor, in bytes.', start)
    src = src[:start] + r'''/* 音频线程按 SDL3 请求的字节数分块混音，避免大回调超出上游缓冲容量。
 * SDL 流负责设备格式转换；诊断默认 dummy，不伪装物理声卡。 */
extern void fy_music_mix(int16_t *pcm,int samples);
static void SDLCALL fy_audio_callback(void *ud, SDL_AudioStream *stream, int additional, int total) {
    (void)ud; (void)total;
    int16_t pcm[2048];
    while (additional > 0) {
        int n = additional > (int)sizeof(pcm) ? (int)sizeof(pcm) : (additional + 3) & ~3;
        mix(NULL, (Uint8 *)pcm, n);
        /* WAV 混音之后再叠加音乐，避免音效音量改变背景音乐。 */
        fy_music_mix(pcm,n/2);
        if (!SDL_PutAudioStreamData(stream, pcm, n)) { atomic_fetch_add(&g_audio_errors, 1); break; }
        atomic_fetch_add(&g_audio_callbacks, 1);
        additional -= n;
    }
}
static void fy_audio_close(void) {
    if (g_stream_device) { SDL_DestroyAudioStream(g_stream_device); g_stream_device = NULL; }
    fprintf(stderr,"[音频] 回调提交=%u 失败=%u\n",atomic_load(&g_audio_callbacks),atomic_load(&g_audio_errors));
    if (g_audio_ok == 1) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    g_audio_ok = -1;
}
static int audio_open(void) {
    if (g_audio_ok >= 0) return g_audio_ok;
    g_audio_ok = 0;
    /* 无声卡时保持混音时钟运转。用户显式指定的驱动失败时保留原错误。 */
    bool fallback = !SDL_GetHint(SDL_HINT_AUDIO_DRIVER);
    SDL_AudioSpec spec = { .format=SDL_AUDIO_S16, .channels=2, .freq=OUT_RATE };
    for (;;) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            g_stream_device = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, fy_audio_callback, NULL);
            if (g_stream_device && SDL_ResumeAudioStreamDevice(g_stream_device)) break;
            fprintf(stderr,"[音频] 默认设备打开失败：%s\n",SDL_GetError());
            if (g_stream_device) SDL_DestroyAudioStream(g_stream_device);
            g_stream_device = NULL;
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        } else fprintf(stderr,"[音频] 初始化失败：%s\n",SDL_GetError());
        if (!fallback || !SDL_SetHint(SDL_HINT_AUDIO_DRIVER,"dummy")) return 0;
        fprintf(stderr,"[音频] 无可用播放设备，降级到静音输出\n");
        fallback = false;
    }
    g_audio_ok = 1;
    atexit(fy_audio_close);
    fprintf(stderr,"[SDL3 音频] driver=%s PCM=%d Hz 双声道（dummy 不产生可听声音）\n",SDL_GetCurrentAudioDriver(),OUT_RATE);
    return 1;
}
/* 自检仅在独立诊断进程暂停真实回调，调用同一个上游混音核心，避免竞争。 */
int fy_audio_pause(void) { return SDL_PauseAudioStreamDevice(g_stream_device); }
int fy_audio_resume(void) { return SDL_ResumeAudioStreamDevice(g_stream_device); }
void fy_audio_mix_test(int16_t *pcm, int bytes) { mix(NULL,(Uint8 *)pcm,bytes); }
unsigned fy_audio_callback_count(void) { return atomic_load(&g_audio_callbacks); }
unsigned fy_audio_error_count(void) { return atomic_load(&g_audio_errors); }

''' + src[end:]
    # 保留 PCM 帧结构的必要约束，避免零长度、错误行距及过大的缓冲进入混音器。
    replace('if (!d || !out) RET(DSERR_INVALIDPARAM, 4);',
            'if (!d || !out || A32(3) || (MEM32(d)!=20 && MEM32(d)!=36)) RET(DSERR_INVALIDPARAM, 4);\n    MEM32(out)=0;')
    replace('if (b->primary) bytes = 4096 * 4;', '''if (b->primary) bytes = 4096 * 4;
    if (b->rate < 100 || b->rate > 100000 || b->block != b->channels * (b->bits/8) || !bytes || bytes > 16u*1024*1024 || bytes % (uint32_t)b->block) { free(b); RET(DSERR_INVALIDPARAM,4); }
    fprintf(stderr,"[音频缓冲] flags=%08X bytes=%u PCM=%d/%d/%d primary=%d\\n",flags,bytes,b->rate,b->channels,b->bits,b->primary);''')
    replace('dsbuf *b = (dsbuf *)calloc(1, sizeof *b);', 'dsbuf *b = (dsbuf *)calloc(1, sizeof *b);\n    if (!b) RET(0x8007000eu,4);')
    replace('*b->data_refs = 1;', 'if (!b->data || !b->data_refs) { if (b->data) hle_free(b->data); free(b->data_refs); free(b); RET(0x8007000eu,4); }\n    *b->data_refs = 1;')
    replace('if (b->bits == 8) memset(b->data, 128, bytes);', 'if (b->data && b->bits == 8) memset(b->data, 128, bytes);')
    # Guest 锁定区可被游戏直接修改；音频线程只读已提交的宿主快照，
    # Unlock 时复制实际变动区，避免跨线程读取正在写入的 Guest 样本。
    replace('int *data_refs;             /* shared with duplicates */',
            'int *data_refs;             /* shared with duplicates */\n    uint8_t *mix_data; /* 共享的已提交 PCM 快照 */\n    uint32_t lock_off, lock_len; int locked;')
    replace('const uint8_t *p = b->data +', 'const uint8_t *p = b->mix_data +')
    replace('b->data_refs = (int *)malloc(sizeof(int));', 'b->data_refs = (int *)malloc(sizeof(int));\n    b->mix_data = malloc(bytes);')
    replace('if (!b->data || !b->data_refs) { if (b->data) hle_free(b->data); free(b->data_refs); free(b); RET(0x8007000eu,4); }',
            'if (!b->data || !b->data_refs || !b->mix_data) { if (b->data) hle_free(b->data); free(b->mix_data); free(b->data_refs); free(b); RET(0x8007000eu,4); }\n    memcpy(b->mix_data,b->data,bytes);')
    replace('if (--*b->data_refs == 0) { hle_free(b->data); free(b->data_refs); }', 'if (--*b->data_refs == 0) { hle_free(b->data); free(b->mix_data); free(b->data_refs); }')
    replace('if (!o) { hle_free(b->data); free(b->data_refs); free(b); RET(DSERR_INVALIDPARAM, 4); }', 'if (!o) { hle_free(b->data); free(b->mix_data); free(b->data_refs); free(b); RET(DSERR_INVALIDPARAM, 4); }')
    replace('if (off >= b->bytes || n > b->bytes) RET(DSERR_INVALIDPARAM, 8);', 'if (b->locked || off >= b->bytes || !n || n > b->bytes || (fl & ~3u) || !A32(3) || !A32(4) || (n > b->bytes-off && (!A32(5) || !A32(6)))) RET(DSERR_INVALIDPARAM, 8);\n    b->locked=1; b->lock_off=off; b->lock_len=n;')
    replace('static void b_Unlock(void) { RET(DS_OK, 5); }            /* (this, p1, n1, p2, n2): the memory is the buffer */', r'''static void b_Unlock(void) {
    dsbuf *b=buf_of(A32(0));
    if (!b || !b->locked) RET(DSERR_INVALIDCALL,5);
    uint32_t n1=b->lock_len<b->bytes-b->lock_off?b->lock_len:b->bytes-b->lock_off;
    uint32_t n2=b->lock_len-n1;
    if (A32(1)!=hle_va(b->data+b->lock_off) || A32(2)!=n1 || (n2 && A32(3)!=hle_va(b->data)) || A32(4)!=n2) RET(DSERR_INVALIDPARAM,5);
    pthread_mutex_lock(&g_mix);
    memcpy(b->mix_data+b->lock_off,b->data+b->lock_off,n1);
    if (n2) memcpy(b->mix_data,b->data,n2);
    pthread_mutex_unlock(&g_mix);
    b->locked=0; RET(DS_OK,5);
}''')
    replace('if (!src || !A32(2)) RET(DSERR_INVALIDPARAM, 3);', 'if (!src || src->primary || src->locked || !A32(2)) RET(DSERR_INVALIDPARAM, 3);\n    MEM32(A32(2))=0;')
    replace('dsbuf *b = (dsbuf *)malloc(sizeof *b);', 'dsbuf *b = (dsbuf *)malloc(sizeof *b);\n    if (!b) RET(0x8007000eu,3);')
    replace('b->playing = 0, b->pos = 0;', 'b->playing = 0, b->pos = 0; b->mixed=0; b->locked=0;')
    replace('MEM32(A32(2)) = o;\n    RET(o ? DS_OK : DSERR_INVALIDPARAM, 3);', 'if (!o) { --*b->data_refs; free(b); RET(DSERR_INVALIDPARAM,3); }\n    MEM32(A32(2)) = o; RET(DS_OK,3);')
    # 原版使用主缓冲 SetFormat。拒绝不合法的 PCM 或修改次级缓冲的固定帧格式。
    replace('if (b && w) b->channels = MEM16(w + 2), b->rate = (int)MEM32(w + 4), b->bits = MEM16(w + 14), b->block = MEM16(w + 12);',
            'if (!b || !b->primary || !w || MEM16(w)!=1 || (MEM16(w+2)!=1 && MEM16(w+2)!=2) || (MEM16(w+14)!=8 && MEM16(w+14)!=16) || MEM16(w+12)!=MEM16(w+2)*(MEM16(w+14)/8) || MEM32(w+4)<100 || MEM32(w+4)>100000) RET(DSERR_INVALIDPARAM,2);\n    pthread_mutex_lock(&g_mix);\n    b->channels = MEM16(w + 2), b->rate = (int)MEM32(w + 4), b->bits = MEM16(w + 14), b->block = MEM16(w + 12);\n    pthread_mutex_unlock(&g_mix);\n    fprintf(stderr,"[音频] 主缓冲格式=%d/%d/%d\\n",b->rate,b->channels,b->bits);')
    # 主音量由游戏线程设置，音频回调读取；使用原子变量避免数据竞争。
    replace('static float g_master = 1.0f;', 'static _Atomic float g_master = 1.0f;')
    replace('for (int k = 0; k < 2 * frames; k++) {\n        float v = acc[k] * g_master * 32767.0f;', 'float master=atomic_load(&g_master);\n    for (int k = 0; k < 2 * frames; k++) {\n        float v = acc[k] * master * 32767.0f;')
    # 修正游戏请求的协作级别，检查窗口句柄但不改变宿主系统的音频策略。
    replace('static void d_SetCooperativeLevel(void) { RET(DS_OK, 3); }', '''extern int fy_window_extent(uint32_t hwnd,int *w,int *h);
static void d_SetCooperativeLevel(void) {
    int w,h; uint32_t level=A32(2);
    if (!fy_window_extent(A32(1),&w,&h) || level<1 || level>4) RET(DSERR_INVALIDPARAM,3);
    MEM32(A32(0)+8)=level;
    fprintf(stderr,"[音频] 协作级别=%u HWND=%08X\\n",level,A32(1)); RET(DS_OK,3);
}''')
    replace('static void d_Compact(void) { RET(DS_OK, 1); }', 'static void d_Compact(void) { /* 软件缓冲不需要硬件显存整理。 */ RET(MEM32(A32(0)+8)>=2 ? DS_OK : DSERR_PRIOLEVELNEEDED,1); }')
    # 对尚未验证的扬声器布局设置明确拒绝，而不是声称修改了实际输出设备。
    replace('static void d_SetSpeakerConfig(void) { RET(DS_OK, 2); }', '''static void d_SetSpeakerConfig(void) {
    fprintf(stderr,"[音频] 原版请求扬声器配置=%08X，宿主保持 SDL 双声道\\n",A32(1));
    /* 低字节4是立体声；其他布局不能假称已实现。 */
    if ((A32(1)&255u)!=4) RET(0x80004001u,2);
    RET(DS_OK,2);
}''')
    replace('if (!A32(1)) RET(DSERR_INVALIDPARAM, 3);', 'if (!A32(1) || A32(0) || A32(2)) RET(DSERR_INVALIDPARAM, 3);')
    # DirectSound 查询必须匹配完整 GUID。禁止上游默认将任意 IID 当作自身。
    replace('static void b_QueryInterface(void) {', r'''static int fy_ds_iid(uint32_t va,uint32_t id) {
    static const uint8_t tail[12]={0x81,0x49,0xce,0x11,0xa5,0x21,0,0x20,0xaf,0x0b,0xe5,0x60};
    return va && MEM32(va)==id && !memcmp((uint8_t*)hle_ptr(va)+4,tail,12);
}
static int fy_unknown_iid(uint32_t va) {
    static const uint8_t iid[16]={0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
    return va && !memcmp(hle_ptr(va),iid,16);
}
static void d_query(void) {
    if (!A32(2)) RET(0x80004003u,3);
    MEM32(A32(2))=0;
    if (!fy_unknown_iid(A32(1)) && !fy_ds_iid(A32(1),0x279afa83u)) RET(0x80004002u,3);
    MEM32(A32(2))=A32(0); ++MEM32(A32(0)+4); RET(0,3);
}
static void b_QueryInterface(void) {''')
    replace('uint32_t self = A32(0), d1 = A32(1) ? MEM32(A32(1)) : 0, out = A32(2);', 'uint32_t self=A32(0), out=A32(2);\n    if (!out) RET(0x80004003u,3);\n    MEM32(out)=0;')
    replace('if (d1 == 0x279AFA86u && b)', 'if (fy_ds_iid(A32(1),0x279AFA86u) && b && !b->primary && (b->flags&0x10u))')
    replace('if (d1 == 0x279AFA84u)', 'if (fy_ds_iid(A32(1),0x279AFA84u) && b && b->primary && (b->flags&0x10u))')
    replace('if (out) MEM32(out) = self;\n    MEM32(self + 4)++;', 'if (!b || (!fy_unknown_iid(A32(1)) && !fy_ds_iid(A32(1),0x279afa85u))) RET(0x80004002u,3);\n    MEM32(out)=self;\n    MEM32(self + 4)++;')
    replace('{ "IDirectSound::QueryInterface", hle_com_QueryInterface }', '{ "IDirectSound::QueryInterface", d_query }')
    # 回放状态由音频线程更新；在同一把锁下取样，避免读写竞争。
    replace('if (A32(1) && b) MEM32(A32(1)) = (b->playing ? DSBSTATUS_PLAYING : 0u) | (b->playing && b->looping ? DSBSTATUS_LOOPING : 0u);',
            'pthread_mutex_lock(&g_mix);\n    if (A32(1) && b) MEM32(A32(1)) = (b->playing ? DSBSTATUS_PLAYING : 0u) | (b->playing && b->looping ? DSBSTATUS_LOOPING : 0u);\n    pthread_mutex_unlock(&g_mix);')
    replace('pthread_mutex_unlock(&g_mix);\n    if (b->bytes) play %= b->bytes;', 'int playing=b->playing;\n    pthread_mutex_unlock(&g_mix);\n    if (b->bytes) play %= b->bytes;')
    replace('(play + (b->playing ? lead : 0))', '(play + (playing ? lead : 0))')
    replace('if (A32(1)) b->rate = (int)A32(1);', 'if (A32(1)<100 || A32(1)>100000) { pthread_mutex_unlock(&g_mix); RET(DSERR_INVALIDPARAM,2); }\n    b->rate = (int)A32(1);')
    # 尚未恢复的3D参数不可返回虚假成功；保留上游可用的距离与方向计算。
    for n,args in [('t_ok2',3),('t_ok3',4),('t_ok4',5),('t_zero1',2),('t_zero2',3)]:
        start=src.index('static void '+n+'(void) {')
        end=src.index('\n',start)
        src=src[:start]+f'static void {n}(void) {{ hle_fatal("尚未实现的 DirectSound 3D 参数接口 caller=%08X",g_cur_func); }}'+src[end:]
    # 上游来源保留原文件，派生代码由构建过程生成，不分发上游源码压缩包。
    path=hle/'dsound_sdl3.c'
    path.write_text(src, encoding='utf-8')
    return path
