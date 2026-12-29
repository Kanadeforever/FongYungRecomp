/* SPDX-License-Identifier: GPL-3.0-only */
#include <vector>

/* 实际使用 C++ 标准库，验证同一套 MinGW-w64 C++ 运行库的静态链接。 */
extern "C" int check_cpp(void) {
    std::vector<int> values{40, 2};
    return values[0] + values[1];
}
