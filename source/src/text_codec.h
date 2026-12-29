/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FY_TEXT_CODEC_H
#define FY_TEXT_CODEC_H
#include <stddef.h>
#include <stdint.h>
/* 输入为显式长度的原版字节；输出长度以字节计，不自动追加终止符。
 * 传入空输出指针可查询长度。失败时不写入输出，以免破坏调用者的缓冲区。 */
enum { FY_TEXT_OK=0, FY_TEXT_INVALID=1, FY_TEXT_SMALL=2 };
enum { FY_UTF8=8, FY_UTF16LE=16 };
int fy_cp950_decode(const uint8_t *input, size_t size, unsigned encoding,
                    uint8_t *output, size_t capacity, size_t *written);
/* 反向转换采用 Python CP950 编码器的规范映射（含少量别名），不自动替代非法字符。 */
int fy_cp950_encode_utf16le(const uint8_t *input, size_t size,
                          uint8_t *output, size_t capacity, size_t *written);
#endif
