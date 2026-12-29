/* SPDX-License-Identifier: GPL-3.0-only */
#include "gdl_text.h"
#include <string.h>
/* 原版字段为小端，不直接转换为结构体指针，避免对齐及宿主字节序问题。 */
static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
int fy_gdl_open(fy_gdl_view *view, const uint8_t *bytes, size_t size) {
    if (!view) return FY_TEXT_INVALID;
    memset(view, 0, sizeof(*view));
    /* 20 字节文件头：签名、索引偏移、版本、条目数、索引步长。 */
    if (!bytes || size<20 || size>UINT32_MAX || read32(bytes)!=0x1234 ||
        read32(bytes+4)!=20 || read32(bytes+8)!=1 || read32(bytes+16)!=16)
        return FY_TEXT_INVALID;
    uint32_t count=read32(bytes+12);
    /* 先做除法检查，再计算索引结尾，避免恶意数量导致整数溢出。 */
    if (!count || count>(size-20)/16) return FY_TEXT_INVALID;
    size_t start=20+(size_t)count*16, prev=start;
    for (uint32_t i=0;i<count;i++) {
        const uint8_t *row=bytes+20+(size_t)i*16;
        const uint8_t *end=memchr(row,0,12);
        size_t offset=read32(row+12);
        /* 名称是 ASCII 标识，NUL 后为不透明填充；不读取填充为文字。 */
        if (!end || end==row) return FY_TEXT_INVALID;
        for (const uint8_t *p=row;p<end;p++) if (*p<0x20 || *p>0x7e) return FY_TEXT_INVALID;
        /* 已确认样本无索引后空隙，正文偏移严格递增且末条非空。 */
        if (offset>=size || (i==0 ? offset!=start : offset<=prev)) return FY_TEXT_INVALID;
        prev=offset;
    }
    view->bytes=bytes; view->size=size; view->count=count;
    return FY_TEXT_OK;
}
int fy_gdl_entry(const fy_gdl_view *view, uint32_t index,
                 const uint8_t **name, size_t *name_size,
                 const uint8_t **text, size_t *text_size) {
    if (!view || !view->bytes || index>=view->count || !name || !name_size || !text || !text_size)
        return FY_TEXT_INVALID;
    /* 打开时已检查目录，后续按索引直接访问，不在每次绘制时重新扫描文件。 */
    const uint8_t *row=view->bytes+20+(size_t)index*16;
    size_t begin=read32(row+12);
    size_t end=index+1<view->count ? read32(row+28) : view->size;
    *name=row; *name_size=(size_t)((const uint8_t *)memchr(row,0,12)-row);
    *text=view->bytes+begin; *text_size=end-begin;
    return FY_TEXT_OK;
}
int fy_gdl_decode(const fy_gdl_view *view, uint32_t index, unsigned encoding,
                  uint8_t *output, size_t capacity, size_t *written) {
    const uint8_t *name,*text;
    size_t name_size,text_size;
    if (!written) return FY_TEXT_INVALID;
    *written=0;
    if (fy_gdl_entry(view,index,&name,&name_size,&text,&text_size)!=FY_TEXT_OK) return FY_TEXT_INVALID;
    /* 文本长度由目录偏移决定，不使用 strlen，不删除 #、/、^ 等原版标记。 */
    return fy_cp950_decode(text,text_size,encoding,output,capacity,written);
}
