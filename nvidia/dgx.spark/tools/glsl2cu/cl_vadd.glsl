#version 310 es
precision highp float;
precision highp int;

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(std430, binding = 0) buffer ClBuf0 { float s0[]; };
layout(std430, binding = 1) buffer ClBuf1 { float s1[]; };
layout(std430, binding = 2) buffer ClBuf2 { float s2[]; };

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
        s2[s3] = (s0[s3] + s1[s3]);
    }
}
