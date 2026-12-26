/*
 * GPU version of the frei0r plugin "gamma", for the preview. A port of
 * src/filter/gamma/gamma.c from frei0r 3.9.2, Copyright (C) 2004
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
    return vec4(clamp(pow(pixel.rgb, vec3(1.0 / (P0 * 4.0))), 0.0, 1.0), pixel.a);
}
