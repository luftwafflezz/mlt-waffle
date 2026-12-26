/*
 * GPU version of the frei0r plugin "brightness", for the preview. A port of
 * src/filter/brightness/brightness.c from frei0r 3.9.2, Copyright (C) 2004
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
    ivec3 c = ivec3(round(pixel.rgb * 255.0));
    int amount = int((P0 - 0.5) * 512.0);
    c = amount < 0 ? (c * (256 + amount)) >> 8 : c + (((256 - c) * amount) >> 8);
    return vec4(vec3(clamp(c, 0, 255)) / 255.0, pixel.a);
}
