# SPDX-License-Identifier: GPL-3.0-only
"""从固定 SDL tri_texture 顶点着色器派生 XYZ 版本，保留其原始许可。
仅处理已校验版本的确切 SPIR-V 指令。正式多后端着色器编译链建立后可替换此工具。
"""
import hashlib
import re
import struct
from pathlib import Path

SOURCE_SHA256 = "f410a059af62ba162e54beee19fa3e05360e1c6da32e831d5421fa17f0c6d59c"

def prepare_scene_shader(shader_dir: Path, output: Path):
    # 上游输入是 C 数组，不执行其内容；哈希不符时拒绝派生。
    text = (shader_dir / 'tri_texture.vert.spv.h').read_text(encoding='utf-8')
    data = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})\b', text))
    if hashlib.sha256(data).hexdigest() != SOURCE_SHA256:
        raise ValueError('SDL 顶点着色器不匹配固定版本')
    words = list(struct.unpack('<%dI' % (len(data)//4), data))
    if words[:5] != [0x07230203, 0x10000, 0xe0000, 36, 0]:
        raise ValueError('SPIR-V 头不匹配')
    # 新类型 36/37：vec3 和指向 Input vec3 的指针。新结果 38：Z。
    result = words[:5]
    result[3] = 39
    changes = 0
    def inst(op, *args):
        return [((len(args)+1)<<16)|op, *args]
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xffff
        args = words[i+1:i+n]
        if not n or i+n > len(words):
            raise ValueError('SPIR-V 指令长度无效')
        if op == 59 and args == [17, 9, 2]:
            # 在全局变量之前声明新类型。
            result += inst(23, 36, 12, 3) + inst(32, 37, 1, 36)
            changes += 1
        if op == 59 and args == [19, 2, 1]:
            args = [37, 2, 1]
            changes += 1
        if op == 61 and args == [18, 27, 2]:
            args = [36, 27, 2]
            changes += 1
        if op == 80 and args == [15, 34, 32, 33, 13, 14]:
            # float4(X,Y,0,1) 改为 float4(X,Y,Z,1)，保留 MVP 及 UV、颜色语义。
            result += inst(81, 12, 38, 27, 2)
            args = [15, 34, 32, 33, 38, 14]
            changes += 1
        result += inst(op, *args)
        i += n
    if changes != 4:
        raise ValueError('派生着色器修改数量不匹配')
    data = struct.pack('<%dI' % len(result), *result)
    output.parent.mkdir(parents=True, exist_ok=True)
    rows = [', '.join('0x%02x' % x for x in data[i:i+12]) for i in range(0,len(data),12)]
    output.write_text('/* SDL tri_texture 派生着色器，保留 SDL 许可证。 */\n'
                      'static const unsigned char fy_scene_vert_spv[] = {\n  '
                      + ',\n  '.join(rows) + '\n};\n', encoding='utf-8')
    prepare_key_shader(shader_dir, output.with_name('fy_scene_key.frag.spv.h'))


def prepare_key_shader(shader_dir: Path, output: Path):
    """从固定 RGB 片元着色器派生源色键丢弃版本；保留漫反射 Alpha 输出。"""
    text = (shader_dir / 'texture_rgb.frag.spv.h').read_text(encoding='utf-8')
    data = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})\b', text))
    if hashlib.sha256(data).hexdigest() != "1df6053a9751a9eac60f61efb79ad53bf0ebf80c667b775a742f867363775d03":
        raise ValueError('SDL RGB 片元着色器不匹配固定版本')
    words = list(struct.unpack('<%dI' % (len(data)//4), data))
    if words[:5] != [0x07230203, 0x10000, 0xe0000, 47, 0]:
        raise ValueError('RGB SPIR-V 头不匹配')
    result = words[:5]
    result[3] = 53
    def inst(op, *args):
        return [((len(args)+1)<<16)|op, *args]
    changes = 0
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xffff
        args = words[i+1:i+n]
        if not n or i+n > len(words):
            raise ValueError('SPIR-V 指令长度无效')
        if op == 59 and args == [16, 6, 2]:
            # 布尔类型与浮点零，用于检查真实采样 Alpha。
            result += inst(20, 47) + inst(43, 13, 48, 0)
            changes += 1
        result += inst(op, *args)
        if op == 87 and args == [19, 35, 34, 31, 0]:
            # 透明像素必须在颜色及深度写入前丢弃，不能仅输出零 Alpha。
            # 49=采样 Alpha，50=比较结果，51=丢弃块，52=合流块。
            result += inst(81, 13, 49, 35, 3)
            result += inst(180, 47, 50, 49, 48)
            result += inst(247, 52, 0) + inst(250, 50, 51, 52)
            result += inst(248, 51) + inst(252) + inst(248, 52)
            changes += 1
        i += n
    if changes != 2:
        raise ValueError('色键着色器派生位置不匹配')
    data = struct.pack('<%dI' % len(result), *result)
    output.parent.mkdir(parents=True, exist_ok=True)
    rows = [', '.join('0x%02x' % x for x in data[i:i+12]) for i in range(0,len(data),12)]
    output.write_text('/* SDL texture_rgb 派生色键着色器，保留 SDL 许可证。 */\n'
                      'static const unsigned char fy_scene_key_frag_spv[] = {\n  '
                      + ',\n  '.join(rows) + '\n};\n', encoding='utf-8')


def compile_specular_shaders():
    """用本机 Vulkan SDK 重新生成镜面着色器头文件。日常构建直接读取已提交的头文件。"""
    import subprocess
    source = Path(__file__).resolve().parents[1]
    shaders = source / "src/shaders"
    temp = source.parent / ".build/specular-shaders"
    temp.mkdir(parents=True, exist_ok=True)
    variants = (
        ("specular_vert", "specular.vert", ("-Os",)),
        ("many_lights", "specular.vert", ("-Os", "-DMANY_LIGHTS")),
        ("pack565", "pack565.comp", ("-Os",)),
        ("rgb565", "rgb565.comp", ("-Os",)),
        ("specular_frag", "specular.frag", ()),
        ("specular_texture", "specular.frag", ("-DTEXTURED=1",)),
        ("specular_keyed", "specular.frag", ("-DTEXTURED=1", "-DKEYED=1")),
    )
    rows = ["/* SPDX-License-Identifier: GPL-3.0-only */",
            "/* 由同目录 GLSL 编译。生成命令见工具说明。 */",
            "#ifndef FY_SPECULAR_SPV_H", "#define FY_SPECULAR_SPV_H", "#include <stdint.h>"]
    compute=[rows[0],"/* 由 RGB565 上传和回读计算着色器生成。 */"]
    for name, filename, defines in variants:
        binary = temp / (name + ".spv")
        # SDL GPU 使用 SPIR-V，编译器失败时保留上一次可用头文件。
        subprocess.run(["glslangValidator", "-V", *defines, str(shaders / filename), "-o", str(binary)], check=True)
        data = binary.read_bytes()
        words = struct.unpack(f"<{len(data)//4}I", data)
        # 纹理转换模块独立编译，只引入计算着色器，避免重复嵌入三维管线。
        block = [f"static const uint32_t {name}_spv[]={{"]
        for i in range(0,len(words),8):
            block.append("    "+",".join(f"0x{x:08x}" for x in words[i:i+8])+",")
        block.append("};")
        if name in ("rgb565","pack565"):
            compute.extend(block)
        else:
            rows.extend(block)
    rows.append("#endif")
    (shaders / "rgb565_spv.h").write_text("\n".join(compute)+"\n", encoding="utf-8", newline="\r\n")
    (shaders / "specular_spv.h").write_text("\n".join(rows)+"\n", encoding="utf-8", newline="\r\n")


if __name__ == "__main__":
    compile_specular_shaders()
