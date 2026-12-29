# SPDX-License-Identifier: GPL-3.0-only
"""只读索引原版场景、脚本及存档目录，不导出资产正文。"""
import argparse
import json
import math
from pathlib import Path
import struct


def scene(path):
    data = path.read_bytes()
    # 18 字节签名和版本之后是块数量，目录中的偏移以文件起点为基准。
    signature = b"SBBS Scene File\x00\x03\x01"
    if len(data) < 20 or not data.startswith(signature):
        raise ValueError(f"{path} 的场景文件头不匹配")
    count, = struct.unpack_from("<H", data, 18)
    directory_end = 20 + count * 16
    if not count or directory_end > len(data):
        raise ValueError(f"{path} 的场景目录越界")
    blocks = []
    for kind, entries, offset, auxiliary, size in struct.iter_unpack("<HHIII", data[20:directory_end]):
        if offset < directory_end or offset + size > len(data):
            raise ValueError(f"{path} 的场景块 {kind} 越界")
        # 中间字段可能是步长或版本参数，未确认前原样记录。
        blocks.append(dict(kind=kind, entries=entries, offset=offset, auxiliary=auxiliary, size=size))
    # 原版读取第 1 块后，00456110 以编号搜索其中的 28 字节入口记录。
    first = blocks[0]
    if first["kind"] != 1 or first["size"] != 28 * first["entries"]:
        raise ValueError(f"{path} 的场景入口目录尺寸不符")
    start = first["offset"]
    markers = {}
    for number, *values in struct.iter_unpack("<i6f", data[start:start+first["size"]]):
        if number in markers or not all(map(math.isfinite, values)):
            raise ValueError(f"{path} 的入口编号重复或坐标无效")
        markers[number] = dict(position=values[:3], direction=values[3:])
    return dict(size=len(data), blocks=blocks, entry_markers=markers)


def environment(path):
    data = path.read_bytes()
    # 0044E5A7 读取 40 字节头，随后读取 count × 20 项目录。
    if len(data) < 40 or not data.startswith(b"VFFV file head."):
        raise ValueError(f"{path} 的环境文件头不匹配")
    count, = struct.unpack_from("<I", data, 36)
    end = 40 + count * 20
    if not count or end > len(data):
        raise ValueError(f"{path} 的环境目录越界")
    result = []
    for name, offset, size in struct.iter_unpack("<12sII", data[40:end]):
        if offset < end or offset + size > len(data):
            raise ValueError(f"{path} 的环境记录越界")
        result.append(dict(key=name.split(b"\x00", 1)[0].decode("ascii"), offset=offset, size=size))
    return result


def dialogue_keys(path):
    data = path.read_bytes()
    if len(data) < 20:
        raise ValueError(f"{path} 的 GDL 文件头不完整")
    magic, start, version, count, stride = struct.unpack_from("<5I", data)
    end = start + count * stride
    if (magic, start, version, stride) != (0x1234, 20, 1, 16) or not count or end >= len(data):
        raise ValueError(f"{path} 的 GDL 目录不匹配")
    result = []
    for name, offset in struct.iter_unpack("<12sI", data[start:end]):
        key, separator, _ = name.partition(b"\x00")
        if not separator or not key or not all(32 <= ch <= 126 for ch in key):
            raise ValueError(f"{path} 的 GDL 标识无效")
        if not end <= offset < len(data):
            raise ValueError(f"{path} 的 GDL 正文偏移越界")
        result.append(dict(key=key.decode("ascii"), offset=offset))
    if result[0]["offset"] != end or any(a["offset"] >= b["offset"] for a, b in zip(result, result[1:])):
        raise ValueError(f"{path} 的 GDL 正文偏移顺序无效")
    return result


def resource_directory(path):
    data = path.read_bytes()
    # 004A6427 定位目录，004A6792 将类型 25 的记录保存到资源对象 +0x160。
    if len(data) < 48 or not data.startswith(b"SMMS SwordMan Resource file"):
        raise ValueError(f"{path} 的资源文件头不匹配")
    count, = struct.unpack_from("<H", data, 46)
    end = 48 + 12 * count
    if not count or end > len(data):
        raise ValueError(f"{path} 的资源目录越界")
    directory = {}
    for kind, stride, entries, size, offset in struct.iter_unpack("<4HI", data[48:end]):
        # 004A6476 遇到类型 0 即结束遍历，其后的目录容量是留空的。
        if kind == 0:
            break
        if kind in directory or offset < end or offset + size > len(data):
            raise ValueError(f"{path} 的资源块 {kind} 重复或越界")
        directory[kind] = stride, entries, size, offset
    return data, directory


def resource_table(resource, kind, stride):
    data, directory = resource
    if kind not in directory:
        raise ValueError(f"资源文件缺少类型 {kind}")
    actual_stride, entries, size, offset = directory[kind]
    if not entries or stride != actual_stride or size != stride * entries:
        raise ValueError(f"资源类型 {kind} 的记录尺寸不匹配")
    return data, offset, entries


def scene_table(resource, packages):
    # 004A6792 将类型 25 的记录表保存到资源对象 +0x160。
    stride = 120
    data, offset, entries = resource_table(resource, 25, stride)
    result = {}
    for index in range(entries):
        start = offset + index * stride
        name = data[start:start+12].split(b"\x00", 1)[0].decode("cp950", errors="replace")
        key = data[start+12:start+24].split(b"\x00", 1)[0].decode("ascii")
        if not key or not all(c.isalnum() or c == "_" for c in key):
            raise ValueError(f"场景记录 {index+1} 的包名无效")
        result[index+1] = dict(name=name, key=key, offset=start, package=packages.get(f"scenes/{key.lower()}.sb"))
    return result


def event_table(resource, scenes, packages):
    # 004A67EA 挂接 18 字节事件表，004A67F9 挂接共用的 4 字节指令表。
    data, start, count = resource_table(resource, 30, 18)
    _, instruction_start, instruction_count = resource_table(resource, 31, 4)
    instructions = list(struct.iter_unpack("<BBh", data[instruction_start:instruction_start+4*instruction_count]))
    result = []
    for name, _, _, conditions, actions, first in struct.iter_unpack(
            "<12sBBBBH", data[start:start+18*count]):
        # 条件从 first 开始，动作紧接条件。保留原版索引，暂不解释各指令参数。
        if first + conditions + actions > instruction_count:
            raise ValueError(f"事件记录 {len(result)} 的指令索引越界")
        # 004A9449 比较本事件次数，004A946A/004A947C 检查另一事件是否触发。
        requirements = []
        for opcode, argument, target in instructions[first:first+conditions]:
            if opcode == 1:
                requirements.append(dict(counter_below=target))
            elif opcode in (2, 6):
                if not 0 <= target < count:
                    raise ValueError(f"事件记录 {len(result)} 引用的条件目标越界")
                requirements.append(dict(event_index=target, triggered=bool(argument)))
        # 动作 2/6 都检查目标事件条件，动作 15 将零基场景索引交给加载入口。
        transitions = []
        for opcode, argument, target in instructions[first+conditions:first+conditions+actions]:
            if opcode in (2, 6):
                if not 0 <= target < count:
                    raise ValueError(f"事件记录 {len(result)} 引用的动作目标越界")
                transitions.append(dict(opcode=opcode, event_index=target))
            elif opcode == 11 and (target > 0 or target < -1):
                # 004A9005 添加正编号，004A914F 对负编号取反后移出队伍。
                # -1 进入额外处理路径，暂不当作单纯移除。
                transitions.append(dict(opcode=opcode, party_operation="add" if target > 0 else "remove",
                                        actor_id=abs(target), argument=argument))
            elif opcode == 15:
                destination = scenes.get(target+1)
                package = destination["package"] if destination else None
                # 004AA62F 仅对正编号查表。缺编号时原版回退到场景默认位置。
                marker = packages[package]["entry_markers"].get(argument) if package and argument else None
                if argument == 0:
                    selection = "zero"
                elif not package:
                    selection = "package_unavailable"
                elif marker is None:
                    selection = "default_position"
                else:
                    selection = "marker"
                transitions.append(dict(opcode=opcode, scene_id=target+1, scene=destination,
                                        argument=argument, entry_marker=marker, entry_selection=selection))
        result.append(dict(index=len(result), key=name.split(b"\x00", 1)[0].decode("ascii"),
                           first=first, conditions=conditions, actions=actions,
                           counter_requirements=requirements, transitions=transitions))
    return result


def save_sections(path):
    data = path.read_bytes()
    # 原版读档入口读取 0x54 字节目录。第 7 条是已观察到的结束记录。
    if len(data) < 0x54:
        raise ValueError(f"{path} 的存档目录不完整")
    result = []
    end = 0x54
    for row in struct.iter_unpack("<4HI", data[:end]):
        kind, a, b, size, offset = row
        if offset != end or offset + size > len(data):
            raise ValueError(f"{path} 的存档块 {kind} 越界或与前一块不相邻")
        result.append(dict(kind=kind, field_a=a, field_b=b, size=size, offset=offset))
        end = offset + size
    if end != len(data) or result[-1]["kind"] != 7 or result[-1]["size"]:
        raise ValueError(f"{path} 的存档结束记录不匹配")
    return result


def save_scene_history(data, block, table):
    # 004AD0E0 和 004AD10D 分别写入场景编号、累积项数，随后是每项 8 字节的状态。
    count = block["field_b"]
    offset = block["offset"]
    arrays_size = 4 * count
    if block["size"] < arrays_size:
        raise ValueError("存档第 6 块缺少场景编号或累计项数")
    ids = struct.unpack_from(f"<{count}h", data, offset)
    ends = struct.unpack_from(f"<{count}h", data, offset + 2 * count)
    if block["size"] != arrays_size + 8 * (ends[-1] if ends else 0):
        raise ValueError("存档第 6 块的累计项数与长度不符")
    rows = []
    previous = 0
    for number, end in zip(ids, ends):
        if end < previous:
            raise ValueError("存档第 6 块的累计项数递减")
        rows.append(dict(scene_id=number, scene=table.get(number), count=end-previous,
                         record_offset=offset+arrays_size+8*previous))
        previous = end
    return rows


def save_party(data, block):
    # 004AD4E1 读取成员数，004AD524 从 +0x22 恢复队伍编号向量。
    if block["size"] < 0x22:
        raise ValueError("存档第 2 块缺少队伍成员数量")
    offset = block["offset"]
    count, = struct.unpack_from("<h", data, offset+0x20)
    if count < 0 or 0x22+count*4 > block["size"]:
        raise ValueError("存档第 2 块的队伍编号越界")
    return list(struct.unpack_from(f"<{count}I", data, offset+0x22))


def save_entry(path, table, events):
    blocks = save_sections(path)
    first = next((block for block in blocks if block["kind"] == 1), None)
    if first is None or first["size"] != 0x48:
        raise ValueError(f"{path} 缺少已核验的 0x48 字节场景记录")
    # 004AD3CC 读取有符号 16 位编号，用 (编号 - 1) * 120 查表。
    data = path.read_bytes()
    number, = struct.unpack_from("<h", data, first["offset"] + 0x24)
    party = next((block for block in blocks if block["kind"] == 2), None)
    history = next((block for block in blocks if block["kind"] == 6), None)
    flags = next((block for block in blocks if block["kind"] == 5), None)
    # 004AE686 恢复事件记录 +0x0D，004A8C96 在接受触发时增加该计数。
    flag_values = data[flags["offset"]:flags["offset"]+flags["size"]] if flags else b""
    if len(flag_values) > len(events):
        raise ValueError(f"{path} 的事件计数超过资源表范围")
    nonzero = [dict(index=i, key=events[i]["key"], count=value)
               for i, value in enumerate(flag_values) if value]
    return dict(scene_id=number, scene=table.get(number), blocks=blocks,
                scene_history=save_scene_history(data, history, table) if history else [],
                state_flags=dict(count=len(flag_values), nonzero=len(nonzero)),
                event_counts=nonzero, party_ids=save_party(data, party) if party else [])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("assets", type=Path)
    parser.add_argument("--save-dir", type=Path, help="可选的独立存档目录")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root = args.assets
    scenes = sorted(p for folder in ("scenes", "battlescene") for p in (root / folder).iterdir()
                    if p.suffix.lower() == ".sb" and p.is_file())
    if not scenes:
        parser.error("没有找到场景文件")
    save_dir = args.save_dir or root / "save"
    names = {p.relative_to(root).as_posix().lower(): p.relative_to(root).as_posix() for p in scenes}
    resource = resource_directory(root / "resource/msoul.res")
    table = scene_table(resource, names)
    packages = {p.relative_to(root).as_posix(): scene(p) for p in scenes}
    events = event_table(resource, table, packages)
    environments = environment(root / "environment.dat")
    for row in environments:
        # 同名场景只是核查入口，不代表剧情已到达该场景或存档引用了它。
        row["same_name_packages"] = [names[path] for folder in ("scenes", "battlescene")
                                     if (path := f"{folder}/{row['key'].lower()}.sb") in names]
    result = {
        "scene_table": table,
        "events": events,
        "environment": environments,
        "scenes": packages,
        "cameras": sorted(p.name for p in (root / "camera").iterdir() if p.suffix.lower() == ".sc"),
        "scripts": {p.stem: p.stat().st_size for p in sorted((root / "data/scripts").iterdir())
                    if p.suffix.lower() == ".scp"},
        "dialogue": {name: dialogue_keys(root / name) for name in ("resource/npc.gdl", "data/resource/scp.gdl")},
        "saves": {p.name: save_entry(p, table, events) for p in sorted(save_dir.glob("*.sav"))},
    }
    args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2)+"\n", encoding="utf8", newline="\r\n")
    print(f"已索引 {len(scenes)} 个场景包、{len(result['scripts'])} 个脚本和 {len(result['saves'])} 个存档")


if __name__ == "__main__":
    main()
