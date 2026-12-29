# SPDX-License-Identifier: GPL-3.0-only
"""本地桌面构建和运行的统一入口。"""
from pathlib import Path
import sys

# 将工具目录加入模块搜索路径，避免依赖当前工作目录。
sys.path.insert(0, str(Path(__file__).resolve().parent / 'tools'))
from local_test import main

if __name__ == '__main__':
    raise SystemExit(main())
