# SPDX-License-Identifier: GPL-3.0-only
"""区分开发工作区与从玩家 .build 目录解压的公开构建包。"""
import os


def player_build(root):
    enabled = os.environ.get("FY_PLAYER_BUILD") == "1"
    if enabled and root.name.casefold() != ".build":
        raise ValueError("请将构建包的 source 和 docs 解压到玩家根目录下的 .build。")
    return enabled


def build_state(root):
    # 公开模式的工具链、临时文件、日志和中间产物都在玩家 .build/work 中。
    state = root / ("work" if player_build(root) else ".build")
    if state.resolve() != root.resolve() / state.name:
        raise ValueError("构建工作目录必须位于包内。")
    return state
