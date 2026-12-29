/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FY_GDL_TEXT_H
#define FY_GDL_TEXT_H
#include <stddef.h>
#include <stdint.h>
#include "text_codec.h"
/* 仅借用调用者持有的原始文件缓冲区；打开后必须保证文件内容不变。
 * 记录按原始索引编号读取，允许同名条目，不将名称当作唯一键。 */
typedef struct {
    const uint8_t *bytes;
    size_t size;
    uint32_t count;
} fy_gdl_view;
/* 输入必须是已确认的 0x1234/version 1 格式。失败返回 FY_TEXT_INVALID。 */
int fy_gdl_open(fy_gdl_view *view, const uint8_t *bytes, size_t size);
/* 返回原始名称和正文范围；名称长度不含终止符，正文不要求 NUL。 */
int fy_gdl_entry(const fy_gdl_view *view, uint32_t index,
                 const uint8_t **name, size_t *name_size,
                 const uint8_t **text, size_t *text_size);
/* 直接生成宿主 UTF-8 或 UTF-16LE，支持长度查询，保留原版控制标记。 */
int fy_gdl_decode(const fy_gdl_view *view, uint32_t index, unsigned encoding,
                  uint8_t *output, size_t capacity, size_t *written);
#endif
