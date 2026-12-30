#version 310 es
precision highp float;
precision highp int;

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

layout(std430, binding = 0) buffer ClBuf0 { float s0[]; };
layout(std430, binding = 1) buffer ClBuf1 { float s1[]; };

uniform int s2;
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
        float s4 = s0[s3];
        float s5 = 0.0;
        for (int s6 = 0; (s6 < s2); s6++)
        {
            s5 += ((sin(s4) * cos(s4)) + sqrt((abs(s4) + 1.0)));
            s4 = ((s5) * (0.001) + (s4));
        }
        s1[s3] = s5;
    }
}
