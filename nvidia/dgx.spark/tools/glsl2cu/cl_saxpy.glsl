#version 310 es
precision highp float;
precision highp int;

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(std430, binding = 0) buffer ClBuf0 { float s1[]; };
layout(std430, binding = 1) buffer ClBuf1 { float s2[]; };

uniform float s0;
uniform int u_goff0;
uniform int u_goff1;
uniform int u_goff2;
uniform int u_gsz0;
uniform int u_gsz1;
uniform int u_gsz2;

void main()
{
    if (gl_GlobalInvocationID.x < uint(u_gsz0)) {
        int s3 = (u_goff0 + int(gl_GlobalInvocationID.x));
        vec4 s4 = vec4(s1[(s3) * 4 + 0], s1[(s3) * 4 + 1], s1[(s3) * 4 + 2], s1[(s3) * 4 + 3]);
        vec4 s5 = vec4(s2[(s3) * 4 + 0], s2[(s3) * 4 + 1], s2[(s3) * 4 + 2], s2[(s3) * 4 + 3]);
        s5 = ((s0) * (s4) + (s5));
        s2[(s3) * 4 + 0] = s5.x;
        s2[(s3) * 4 + 1] = s5.y;
        s2[(s3) * 4 + 2] = s5.z;
        s2[(s3) * 4 + 3] = s5.w;
    }
}
