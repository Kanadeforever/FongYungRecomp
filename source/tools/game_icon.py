# SPDX-License-Identifier: GPL-3.0-only
"""从用户提供的 PE 提取 ICO，并将其作为原生 Windows 图标写入本地产物。"""
import ctypes
import struct

from pefile import PE


def extract_icon(exe, destination):
    # 图标组记录只有尺寸及资源编号。组装 ICO 时，用实际图像字节和文件偏移代替编号。
    with PE(str(exe), fast_load=True) as image:
        image.parse_data_directories(directories=[2])
        kinds = {entry.id: entry.directory.entries for entry in image.DIRECTORY_ENTRY_RESOURCE.entries}

        def payload(entry, language=None):
            entries = entry.directory.entries
            lang = next((row for row in entries if row.id == language), entries[0])
            data = lang.data.struct
            return lang.id, image.get_data(data.OffsetToData, data.Size)

        groups = kinds[14]
        group = next((entry for entry in groups if entry.id == 101), groups[0])
        language, table = payload(group)
        images = {entry.id: entry for entry in kinds[3]}
        reserved, kind, count = struct.unpack_from("<HHH", table)
        if reserved or kind != 1 or not count or len(table) < 6+14*count:
            raise ValueError("原版 EXE 图标组格式无效。")
        records = bytearray(table[:6])
        contents = bytearray()
        offset = 6+16*count
        for i in range(count):
            row = 6+14*i
            identifier = struct.unpack_from("<H", table, row+12)[0]
            _, pixels = payload(images[identifier], language)
            if not pixels:
                raise ValueError("原版 EXE 图标组缺少图像。")
            records += table[row:row+8]+struct.pack("<II",len(pixels),offset)
            contents += pixels
            offset += len(pixels)
    destination.write_bytes(records+contents)


def install_icon(exe, icon):
    # 由 Windows 负责写入 PE 资源表。更新失败时丢弃本次修改。
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    begin, update, end = kernel.BeginUpdateResourceW, kernel.UpdateResourceW, kernel.EndUpdateResourceW
    begin.argtypes = [ctypes.c_wchar_p,ctypes.c_int]
    begin.restype = ctypes.c_void_p
    update.argtypes = [ctypes.c_void_p,ctypes.c_void_p,ctypes.c_void_p,ctypes.c_ushort,
                       ctypes.c_void_p,ctypes.c_uint32]
    update.restype = ctypes.c_int
    end.argtypes = [ctypes.c_void_p,ctypes.c_int]
    end.restype = ctypes.c_int
    handle = begin(str(exe),False)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    discard = True
    try:
        def put(kind, identifier, data):
            buffer = ctypes.create_string_buffer(bytes(data))
            if not update(handle,kind,identifier,0,buffer,len(data)):
                raise ctypes.WinError(ctypes.get_last_error())
        data = icon.read_bytes()
        _, _, count = struct.unpack_from("<HHH",data)
        group = bytearray(data[:6])
        for i in range(count):
            row = 6+16*i
            length, offset = struct.unpack_from("<II",data,row+8)
            put(3,i+1,data[offset:offset+length])
            group += data[row:row+12]+struct.pack("<H",i+1)
        put(14,1,group)
        discard = False
    finally:
        if not end(handle,discard) and not discard:
            raise ctypes.WinError(ctypes.get_last_error())
