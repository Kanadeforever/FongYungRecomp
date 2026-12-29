#include <stdint.h>
#include <float.h>

/* 扩展精度测试要求编译器提供真正的 64 位有效精度 long double。 */
#if LDBL_MANT_DIG != 64
#error 此对照夹具需要 x87 扩展精度 long double，请使用 GNU 兼容的 x64 工具链。
#endif
#include <stdio.h>
#include <string.h>

/* 三组候选函数由本地原版 EXE 自动生成；参考函数则执行原始 x87 算术字节。
 * 统一宿主调用接口，便于分别验证 x87 的三种精度设置。 */
typedef void (*MathFn)(float *, const float *, const float *);
#define DECLARE(n) \
    void n##_f32(float *, const float *, const float *); \
    void n##_f64(float *, const float *, const float *); \
    void n##_ext(float *, const float *, const float *); \
    void ref_##n(float *, const float *, const float *);
DECLARE(dot2)
DECLARE(dot3)
DECLARE(cross)

/* 固定种子的伪随机数确保 GCC 与 Clang 使用相同样本。 */
static uint32_t state = 0xc0ffeeu;
static float sample(void) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return (float)(state & 0xffffu) / 32.0f - 1024.0f;
}

static uint32_t bits(float x) {
    uint32_t value;
    /* memcpy 避免违反 C 的严格别名规则。 */
    memcpy(&value, &x, sizeof(value));
    return value;
}

int main(void) {
    const char *names[] = {"dot2", "dot3", "cross"};
    const MathFn reference[] = {ref_dot2, ref_dot3, ref_cross};
    const MathFn native[][3] = {{dot2_f32,dot2_f64,dot2_ext},
                               {dot3_f32,dot3_f64,dot3_ext},
                               {cross_f32,cross_f64,cross_ext}};
    const unsigned short controls[] = {0x007f,0x027f,0x037f};
    const unsigned widths[] = {1,1,3};
    unsigned mismatches[3][3][3] = {{{0}}};
    unsigned short saved;
    /* 默认采用舍入到最近值；保存调用者的 x87 控制字。 */
    __asm__ volatile("fnstcw %0" : "=m"(saved));
    for (unsigned k=0; k<30000; ++k) {
        float a[3], b[3];
        for (unsigned j=0; j<3; ++j) {
            a[j]=sample(); b[j]=sample();
            /* 最后半数样本近似平行，检查减法中的精度损失。 */
            if (k>=15000) b[j]=a[j]*1.00001f+b[j]*0.000001f;
        }
        for (unsigned mode=0; mode<3; ++mode) {
            for (unsigned f=0; f<3; ++f) {
                float expected[3]={0};
                __asm__ volatile("fldcw %0" : : "m"(controls[mode]));
                reference[f](expected,a,b);
                /* 原始算术返回后恢复宿主控制字，确保生成代码使用各自类型的默认精度。 */
                __asm__ volatile("fldcw %0" : : "m"(saved));
                for (unsigned t=0; t<3; ++t) {
                    float actual[3]={0};
                    native[f][t](actual,a,b);
                    for (unsigned j=0; j<widths[f]; ++j)
                        if (bits(actual[j]) != bits(expected[j])) ++mismatches[mode][f][t];
                }
            }
        }
    }
    int failed=0;
    puts("cases=30000; precision=24/53/64; mismatches=f32/f64/extended");
    for (unsigned m=0; m<3; ++m) {
        for (unsigned f=0; f<3; ++f) {
            printf("pc=%u function=%s mismatches=%u/%u/%u components=%u\n",
                   m==0?24u:m==1?53u:64u,names[f],mismatches[m][f][0],mismatches[m][f][1],mismatches[m][f][2],30000u*widths[f]);
            /* 对应精度的生成代码必须逐位一致，其他模式只作为对照。 */
            if (mismatches[m][f][m]) failed=1;
        }
    }
    puts(failed?"FAIL":"PASS");
    return failed;
}
