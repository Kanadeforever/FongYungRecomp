/* SPDX-License-Identifier: GPL-3.0-only */
/* 通过 Guest ABI 验证只读 RIFF 接口；测试 WAV 为程序生成，不含游戏资产。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <fcntl.h>
#include <SDL3/SDL.h>
#include "win32hle.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"[MMIO 回归] 失败 行=%d\n",__LINE__); goto done; } } while (0)

static uint32_t call(const char *name,int count,uint32_t *args) {
    return hle_call_guest(hle_resolve(name),count,args);
}

int fy_mmio_test(void) {
    /* JUNK 块长度为1，故意加入填充字节，验证 RIFF 奇数块跳过逻辑。
     * fmt 为 PCM16 单声道，data 为两个采样。所有数字按小端排列。 */
    unsigned char wav[]={
        'R','I','F','F',50,0,0,0,'W','A','V','E',
        'J','U','N','K',1,0,0,0,0x55,0,
        'f','m','t',' ',16,0,0,0,1,0,1,0,0x44,0xac,0,0,0x88,0x58,1,0,2,0,16,0,
        'd','a','t','a',4,0,0,0,0x34,0x12,0x78,0x56
    };
    /* 独立测试文件仅在工作目录中建立，排他创建避免覆盖任何玩家文件。 */
    char filename[96];
    int fd=-1, ok=0;
    for (unsigned attempt=0; attempt<32 && fd<0; ++attempt) {
        snprintf(filename,sizeof filename,"fy-mmio-test-%llu-%u.tmp",
                 (unsigned long long)SDL_GetTicksNS(),attempt);
#ifdef _WIN32
        fd=open(filename,O_WRONLY|O_CREAT|O_EXCL|O_BINARY,0600);
#else
        fd=open(filename,O_WRONLY|O_CREAT|O_EXCL,0600);
#endif
    }
    const int created=fd>=0;
    uint32_t mark=hle_scratch_mark(), handle=0, form=hle_scratch(20), ck=hle_scratch(20), data=hle_scratch(20);
    uint32_t name=0;
    if (fd<0) goto done;
    /* 写入独立测试文件，后续通过游戏使用的路径映射打开。 */
    ssize_t written=write(fd,wav,sizeof wav);
    close(fd); fd=-1;
    CHECK(written==(ssize_t)sizeof wav);
    name=hle_guest_strdup(filename);
    uint32_t open_args[]={name,0,0};
    CHECK((handle=call("mmioOpenA",3,open_args))!=0);
    MEM32(form+8)=0x45564157u; /* WAVE */
    uint32_t descend[]={handle,form,0,0x20};
    CHECK(!call("mmioDescend",4,descend) && MEM32(form+4)==50);
    MEM32(ck)=0x20746d66u; /* fmt */
    descend[1]=ck;descend[2]=form;descend[3]=0x10;
    CHECK(!call("mmioDescend",4,descend) && MEM32(ck+4)==16);
    uint32_t read[]={handle,data,16};
    CHECK(call("mmioRead",3,read)==16 && MEM16(data)==1 && MEM32(data+4)==44100);
    uint32_t ascend[]={handle,ck,0};
    CHECK(!call("mmioAscend",3,ascend));
    MEM32(ck)=0x61746164u; /* data */
    CHECK(!call("mmioDescend",4,descend) && MEM32(ck+4)==4);
    read[2]=8;MEM32(data+4)=0xdeadbeef;
    CHECK(call("mmioRead",3,read)==4 && MEM32(data)==0x56781234u && MEM32(data+4)==0xdeadbeef);
    read[2]=0xffffffffu;CHECK(call("mmioRead",3,read)==0xffffffffu);
    CHECK(call("mmioDescend",4,descend)==265);
    uint32_t close_args[]={handle,0};
    CHECK(!call("mmioClose",2,close_args));handle=0;
    CHECK(call("mmioClose",2,close_args)!=0);
    /* 损坏的 RIFF 长度不得被接受，即使其标识及类型正确。 */
    wav[4]=wav[5]=wav[6]=wav[7]=0xff;
    FILE *f=fopen(filename,"wb");
    CHECK(f);
    size_t n=fwrite(wav,1,sizeof wav,f);
    int closed=fclose(f);
    CHECK(n==sizeof wav && !closed);
    CHECK((handle=call("mmioOpenA",3,open_args))!=0);
    descend[0]=handle;descend[1]=form;descend[2]=0;descend[3]=0x20;
    CHECK(call("mmioDescend",4,descend)==265);
    close_args[0]=handle;CHECK(!call("mmioClose",2,close_args));handle=0;
    /* 无文件和写入打开都必须失败。 */
    open_args[2]=1;CHECK(!call("mmioOpenA",3,open_args));
    CHECK(!unlink(filename));
    open_args[2]=0;CHECK(!call("mmioOpenA",3,open_args));
    ok=1;
done:
    if (fd>=0) close(fd);
    if (handle) { uint32_t args[]={handle,0};call("mmioClose",2,args); }
    if (name) hle_free(hle_ptr(name));
    if (created) unlink(filename);
    hle_scratch_release(mark);
    fprintf(stderr,"[MMIO Guest ABI] RIFF PCM、奇数块填充、短读、损坏长度及生命周期：%s\n",ok?"通过":"失败");
    return !ok;
}
