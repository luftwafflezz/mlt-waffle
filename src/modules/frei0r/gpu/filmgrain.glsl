/*
 * GPU version of the frei0r plugin "Film Grain" by esmane, for the preview.
 * A port of src/filter/filmgrain/filmgrain.c from frei0r 3.9.2.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
// passes: 2

// The plugin takes its random numbers from rand(). These are independent for
// every pixel and frame, and spread the same way.
uvec3 random3(uvec3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

// 0 to n - 1. The high bits are the better ones.
int below(uint value, int n)
{
    return n < 1 ? 0 : int((value >> 8u) % uint(n));
}

vec4 add_grain(ivec2 p)
{
    // Once per frame: how much contrast is lost, and the flicker
    uvec3 f = random3(uvec3(0xffffffffu, 0xffffffffu, seed));
    int threshold = int(float(below(f.x, int(P6 * 5.0))) + P0 * 40.0);
    int flicker = below(f.y, int(P6 * 8.0));
    if ((f.z & 0x10000u) != 0u)
        flicker = -flicker;

    vec4 pixel = source(p);
    uvec3 r = random3(uvec3(p, seed));
    if (float(r.x) < P5 * 1000.0 / 1.0e9 * 4294967296.0)
        return vec4(vec3((r.y & 0x10000u) == 0u ? 0.0 : 1.0), pixel.a);

    ivec3 c = ivec3(round(pixel.rgb * 255.0));
    c = clamp(clamp(c, ivec3(threshold >> 1), ivec3(255 - threshold)) + flicker, 0, 255);
    int strongest = int(P0 * float(40 + ((c.r + c.g + c.b) >> 5)));
    float grain = float(below(r.z, strongest));
    c = ivec3(max(trunc(vec3(c) - grain * vec3(P1, P2, P3)), 0.0));
    return vec4(vec3(c) / 255.0, pixel.a);
}

vec4 soften(ivec2 p)
{
    vec4 pixel = source(p);
    if (P4 == 0.0)
        return pixel;
    int width = size.x;
    int total = width * size.y;
    int index = p.y * width + p.x;
    int range = below(random3(uvec3(p, seed ^ 0x5bd1e995u)).x, int(P4 * 4.0));
    ivec3 sum = ivec3(round(pixel.rgb * 255.0));
    int count = 1;
    // Off to the upper left, and around the ends of the lines, as in the plugin
    for (int y = -range - 1; y < range; y++) {
        for (int x = -range - 1; x < range; x++) {
            int i = index + y * width + x;
            if (i > 0 && i < total - 1) {
                sum += ivec3(round(source(ivec2(i % width, i / width)).rgb * 255.0));
                count++;
            }
        }
    }
    return vec4(vec3(sum / count) / 255.0, pixel.a);
}

vec4 effect(ivec2 p)
{
    return pass == 0 ? add_grain(p) : soften(p);
}
