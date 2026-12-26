/*
 * GPU version of the frei0r plugin "saturat0r", for the preview. A port of
 * src/filter/saturat0r/saturat0r.c from frei0r 3.9.2, Copyright (C) 2004
 * Jean-Sebastien Senecal.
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

vec4 effect(ivec2 p)
{
    vec4 pixel = source(p);
    vec3 c = round(pixel.rgb * 255.0);
    float saturation = P0 * 8.0;
    // The plugin weighs red as blue and blue as red. Do the same.
    ivec3 weight = ivec3(vec3(7471.0, 38470.0, 19595.0) * (1.0 - saturation));
    ivec3 w = ivec3(c) * weight;
    float grey = float((w.r + w.g + w.b) >> 16);
    return vec4(clamp(trunc(grey + c * saturation), 0.0, 255.0) / 255.0, pixel.a);
}
