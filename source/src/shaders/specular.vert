// SPDX-License-Identifier: GPL-3.0-only
#version 450
// 与现有 XYZ 通路共用行主序矩阵及逻辑坐标。镜面颜色独立插值。
layout(set=1,binding=0,row_major) uniform Transform { mat4 mvp; } transform;
layout(location=0) in vec3 position;
layout(location=1) in vec4 diffuse;
layout(location=2) in vec2 uv;
layout(location=3) in vec3 specular;
layout(location=0) out vec4 out_diffuse;
layout(location=1) out vec2 out_uv;
layout(location=2) out vec3 out_specular;

void main() {
    gl_Position=vec4(position,1.0)*transform.mvp;
    out_diffuse=diffuse;
    out_uv=uv;
    out_specular=specular;
}
