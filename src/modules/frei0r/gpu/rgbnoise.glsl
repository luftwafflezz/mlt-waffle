/*
 * GPU version of the frei0r plugin "rgbnoise", for the preview. A port of
 * src/filter/rgbnoise/rgbnoise.c from frei0r 3.9.2, Copyright 2012 Janne
 * Liljeblad, itself a modified port of the RGB Noise plug-in from Gimp
 * (plug-ins/common/noise-rgb.c, see that for copyrights).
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

uvec4 random4(uvec4 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    v ^= v >> 16u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    return v;
}

vec4 effect(ivec2 p)
{
    vec4 pixel = source(p);
    // Two pairs of normally distributed numbers, by Box and Muller
    vec4 u = (vec4(random4(uvec4(p, seed, 0u)) >> 8u) + 0.5) / 16777216.0;
    vec2 radius = sqrt(-2.0 * log(u.xy));
    vec2 angle = 6.283185307 * u.zw;
    vec3 gauss = vec3(radius * cos(angle), radius.x * sin(angle.x));
    vec3 noise = trunc(P0 * gauss * 127.0);
    return vec4(clamp(round(pixel.rgb * 255.0) + noise, 0.0, 255.0) / 255.0, pixel.a);
}
