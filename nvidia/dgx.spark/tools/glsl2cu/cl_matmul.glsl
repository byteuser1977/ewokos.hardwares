#version 310 es
precision highp float;
precision highp int;

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(std430, binding = 0) buffer ClBuf0 { float s0[]; };
layout(std430, binding = 1) buffer ClBuf1 { float s1[]; };
layout(std430, binding = 2) buffer ClBuf2 { float s2[]; };

uniform int s3;
uniform int u_goff0;
uniform int u_goff1;
uniform int u_goff2;
uniform int u_gsz0;
uniform int u_gsz1;
uniform int u_gsz2;

void main()
{
    if (gl_GlobalInvocationID.x < uint(u_gsz0)) {
        int s4 = (u_goff0 + int(gl_GlobalInvocationID.x));
        int s5 = (u_goff1 + int(gl_GlobalInvocationID.y));
        if (((s5 < s3) && (s4 < s3)))
        {
            float s6 = 0.0;
            for (int s7 = 0; (s7 < s3); s7++)
            {
                s6 += (s0[((s5 * s3) + s7)] * s1[((s7 * s3) + s4)]);
            }
            s2[((s5 * s3) + s4)] = s6;
        }
    }
}
