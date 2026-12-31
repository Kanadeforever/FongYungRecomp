// SPDX-License-Identifier: GPL-3.0-only
#version 450
// 每个光源占五个四维向量，布局与宿主上传的数据逐项对应。
struct Light {
    vec4 directionKind;
    vec4 colorSpecular;
    vec4 positionRange;
    vec4 attenuation;
    vec4 cone;
};
layout(set=1,binding=0,row_major) uniform Transform {
    mat4 mvp;
    vec4 mode; // 顶点类型、镜面开关、活动光源数
    mat4 world;
    vec4 diffuse;
    vec4 emissive;
    vec4 ambient;
    vec4 globalAmbient;
    vec4 specular;
    vec4 eye;
    Light lights[32];
} scene;
#ifdef MANY_LIGHTS
// 仅光源数超过 32 时使用扩展管线，避免普通场景多绑定三个常量区。
layout(set=1,binding=1) uniform Block1 { Light lights[32]; } b1;
layout(set=1,binding=2) uniform Block2 { Light lights[32]; } b2;
layout(set=1,binding=3) uniform Block3 { Light lights[32]; } b3;
#endif
Light readLight(int i) {
#ifdef MANY_LIGHTS
    if (i>=96) return b3.lights[i-96];
    if (i>=64) return b2.lights[i-64];
    if (i>=32) return b1.lights[i-32];
#endif
    return scene.lights[i];
}
layout(location=0) in vec3 position;
// 同一段原版字节存放法线或打包颜色，用整数读取以保留所有位。
layout(location=1) in uvec3 payload;
layout(location=2) in vec2 uv;
layout(location=0) out vec4 out_diffuse;
layout(location=1) out vec2 out_uv;
layout(location=2) out vec3 out_specular;

vec3 unitVector(vec3 v) {
    float size=length(v);
    return size>0.0?v/size:vec3(0);
}

void main() {
    gl_Position=vec4(position,1.0)*scene.mvp;
    out_uv=uv;
    out_specular=vec3(0);
    if (scene.mode.x==0.0) {
        out_diffuse=unpackUnorm4x8(payload.y).bgra;
        if (scene.mode.y>0.0) out_specular=unpackUnorm4x8(payload.z).bgr;
        return;
    }
    if (scene.mode.x==1.0) {
        out_diffuse=vec4(1);
        return;
    }
    // 用世界矩阵的伴随矩阵处理非均匀缩放、压平与镜像。
    mat3 w=mat3(scene.world);
    mat3 adj=mat3(cross(w[1],w[2]),cross(w[2],w[0]),cross(w[0],w[1]));
    vec3 n=unitVector(uintBitsToFloat(payload)*adj);
    if (dot(w[0],adj[0])<0.0) n=-n;
    vec3 point=(vec4(position,1)*scene.world).xyz;
    vec3 towardEye=unitVector(scene.eye.xyz-point);
    vec3 rgb=scene.emissive.rgb+scene.ambient.rgb*scene.globalAmbient.rgb;
    vec3 shine=vec3(0);
    for (int i=0;i<int(scene.mode.z);++i) {
        Light light=readLight(i);
        vec3 dir=unitVector(-light.directionKind.xyz);
        float strength=1.0;
        if (light.directionKind.w>0.0) {
            vec3 delta=light.positionRange.xyz-point;
            float d=length(delta);
            if (d<=0.0 || d>light.positionRange.w) continue;
            vec3 att=light.attenuation.xyz;
            float divisor=att.x+d*(att.y+d*att.z);
            if (divisor<=0.0) continue;
            strength=1.0/divisor;
            // 聚光灯在内外锥之间逐渐衰减，普通点光源只计算距离。
            if (light.directionKind.w==2.0) {
                float cosine=dot(delta,dir)/d;
                vec3 cone=vec3(cos(light.cone.xy*0.5),light.cone.z);
                if (cosine<cone.y) continue;
                if (cosine<cone.x && cone.z>0.0)
                    strength*=pow((cosine-cone.y)/(cone.x-cone.y),cone.z);
            }
            dir=delta/d;
        }
        float lambert=max(dot(n,dir),0.0);
        rgb+=lambert*strength*scene.diffuse.rgb*light.colorSpecular.rgb;
        if (scene.specular.w>0.0 && light.colorSpecular.w>0.0 &&
            lambert>0.0 && dot(towardEye,towardEye)>0.0) {
            vec3 halfway=unitVector(dir+towardEye);
            float weight=pow(clamp(dot(n,halfway),0.0,1.0),scene.specular.w);
            shine+=weight*strength*scene.specular.rgb*light.colorSpecular.rgb;
        }
    }
    // 原版先量化为八位顶点色，再插值并调制纹理。
    out_diffuse=floor(clamp(vec4(rgb,scene.diffuse.a),0.0,1.0)*255.0+0.5)/255.0;
    out_specular=floor(clamp(shine,0.0,1.0)*255.0+0.5)/255.0;
}
