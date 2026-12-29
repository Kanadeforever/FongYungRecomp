// SPDX-License-Identifier: GPL-3.0-only
#version 450
// 对有纹理的版本先调制漫反射，再加镜面光。源色键透明须在加光前丢弃。
#ifdef TEXTURED
layout(set=2,binding=0) uniform sampler2D source_texture;
#endif
layout(location=0) in vec4 diffuse;
layout(location=1) in vec2 uv;
layout(location=2) in vec3 specular;
layout(location=0) out vec4 color;

void main() {
    vec3 base=diffuse.rgb;
#ifdef TEXTURED
    vec4 sample_color=texture(source_texture,uv);
#ifdef KEYED
    if (sample_color.a==0.0) discard;
#endif
    base*=sample_color.rgb;
#endif
    color=vec4(clamp(base+specular,0.0,1.0),diffuse.a);
}
