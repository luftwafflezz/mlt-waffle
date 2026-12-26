/*
 * blend_modes.h -- GLSL for the QPainter composition modes
 * Copyright (C) 2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#ifndef BLEND_MODES_H
#define BLEND_MODES_H

/* Premultiplied Porter-Duff and SVG 1.2 blend modes, numbered the same as
   Qt's QPainter::CompositionMode and movit.overlay compositing. Stored
   samples stay straight. vf_overlay treats an unspecified alpha_mode as
   straight, and overlay_vulkan multiplies the overlay color by its alpha.
   The shader premultiplies, blends, then writes straight alpha. */
#define PLACEBO_BLEND_FUNCTIONS \
    "vec4 premultiply(vec4 c) {                             \n" \
    "    return vec4(c.rgb * c.a, c.a);                     \n" \
    "}                                                      \n" \
    "vec4 unpremultiply(vec4 c) {                           \n" \
    "    float inv = c.a > 1e-4 ? 1.0 / c.a : 0.0;          \n" \
    "    return vec4(c.rgb * inv, c.a);                     \n" \
    "}                                                      \n" \
    "float coverage(float da, float sa) {                   \n" \
    "    return sa + da - sa * da;                          \n" \
    "}                                                      \n" \
    "vec4 blend_clear(vec4 d, vec4 s) {                     \n" \
    "    return vec4(0.0);                                  \n" \
    "}                                                      \n" \
    "vec4 blend_source(vec4 d, vec4 s) { return s; }        \n" \
    "vec4 blend_destination(vec4 d, vec4 s) { return d; }   \n" \
    "vec4 blend_source_over(vec4 d, vec4 s) {               \n" \
    "    return s + d * (1.0 - s.a);                        \n" \
    "}                                                      \n" \
    "vec4 blend_destination_over(vec4 d, vec4 s) {          \n" \
    "    return d + s * (1.0 - d.a);                        \n" \
    "}                                                      \n" \
    "vec4 blend_source_in(vec4 d, vec4 s) {                 \n" \
    "    return vec4(s.rgb * d.a, s.a * d.a);               \n" \
    "}                                                      \n" \
    "vec4 blend_destination_in(vec4 d, vec4 s) {            \n" \
    "    return vec4(d.rgb * s.a, d.a * s.a);               \n" \
    "}                                                      \n" \
    "vec4 blend_source_out(vec4 d, vec4 s) {                \n" \
    "    return vec4(s.rgb * (1.0 - d.a), s.a * (1.0 - d.a));\n" \
    "}                                                      \n" \
    "vec4 blend_destination_out(vec4 d, vec4 s) {           \n" \
    "    return vec4(d.rgb * (1.0 - s.a), d.a * (1.0 - s.a));\n" \
    "}                                                      \n" \
    "vec4 blend_source_atop(vec4 d, vec4 s) {               \n" \
    "    return vec4(s.rgb * d.a + d.rgb * (1.0 - s.a), d.a);\n" \
    "}                                                      \n" \
    "vec4 blend_destination_atop(vec4 d, vec4 s) {          \n" \
    "    return vec4(d.rgb * s.a + s.rgb * (1.0 - d.a), s.a);\n" \
    "}                                                      \n" \
    "vec4 blend_xor(vec4 d, vec4 s) {                       \n" \
    "    return s * (1.0 - d.a) + d * (1.0 - s.a);          \n" \
    "}                                                      \n" \
    "vec4 blend_plus(vec4 d, vec4 s) {                      \n" \
    "    return min(d + s, vec4(1.0));                      \n" \
    "}                                                      \n" \
    "vec4 blend_multiply(vec4 d, vec4 s) {                  \n" \
    "    return vec4(s.rgb * d.rgb + s.rgb * (1.0 - d.a)    \n" \
    "                + d.rgb * (1.0 - s.a),                 \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "vec4 blend_screen(vec4 d, vec4 s) {                    \n" \
    "    return vec4(s.rgb + d.rgb - s.rgb * d.rgb,         \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "vec4 blend_overlay(vec4 d, vec4 s) {                   \n" \
    "    vec3 t = s.rgb * (1.0 - d.a) + d.rgb * (1.0 - s.a);\n" \
    "    vec3 r;                                            \n" \
    "    r.r = 2.0 * d.r < d.a                              \n" \
    "        ? 2.0 * s.r * d.r + t.r                        \n" \
    "        : s.a * d.a - 2.0 * (d.a - d.r) * (s.a - s.r) + t.r;\n" \
    "    r.g = 2.0 * d.g < d.a                              \n" \
    "        ? 2.0 * s.g * d.g + t.g                        \n" \
    "        : s.a * d.a - 2.0 * (d.a - d.g) * (s.a - s.g) + t.g;\n" \
    "    r.b = 2.0 * d.b < d.a                              \n" \
    "        ? 2.0 * s.b * d.b + t.b                        \n" \
    "        : s.a * d.a - 2.0 * (d.a - d.b) * (s.a - s.b) + t.b;\n" \
    "    return vec4(r, coverage(d.a, s.a));                \n" \
    "}                                                      \n" \
    "vec4 blend_darken(vec4 d, vec4 s) {                    \n" \
    "    return vec4(min(s.rgb * d.a, d.rgb * s.a)          \n" \
    "                + s.rgb * (1.0 - d.a)                  \n" \
    "                + d.rgb * (1.0 - s.a),                 \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "vec4 blend_lighten(vec4 d, vec4 s) {                   \n" \
    "    return vec4(max(s.rgb * d.a, d.rgb * s.a)          \n" \
    "                + s.rgb * (1.0 - d.a)                  \n" \
    "                + d.rgb * (1.0 - s.a),                 \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "float dodge_channel(float dst, float src, float da, float sa) {\n" \
    "    float under = src * (1.0 - da) + dst * (1.0 - sa);\n" \
    "    if (src * da + dst * sa >= sa * da)                \n" \
    "        return sa * da + under;                        \n" \
    "    if (src >= sa - 0.001)                             \n" \
    "        return dst * sa + under;                       \n" \
    "    return dst * sa / max(1.0 - src / max(sa, 0.001), 0.001) + under;\n" \
    "}                                                      \n" \
    "vec4 blend_color_dodge(vec4 d, vec4 s) {               \n" \
    "    return vec4(dodge_channel(d.r, s.r, d.a, s.a),     \n" \
    "                dodge_channel(d.g, s.g, d.a, s.a),     \n" \
    "                dodge_channel(d.b, s.b, d.a, s.a),     \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "float burn_channel(float dst, float src, float da, float sa) {\n" \
    "    float under = src * (1.0 - da) + dst * (1.0 - sa);\n" \
    "    if (src * da + dst * sa <= sa * da)                \n" \
    "        return under;                                  \n" \
    "    if (src <= 0.001)                                  \n" \
    "        return dst * sa + under;                       \n" \
    "    return sa * da - (da - dst) * sa / max(src, 0.001) + under;\n" \
    "}                                                      \n" \
    "vec4 blend_color_burn(vec4 d, vec4 s) {                \n" \
    "    return vec4(burn_channel(d.r, s.r, d.a, s.a),      \n" \
    "                burn_channel(d.g, s.g, d.a, s.a),      \n" \
    "                burn_channel(d.b, s.b, d.a, s.a),      \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "vec4 blend_hard_light(vec4 d, vec4 s) {                \n" \
    "    vec3 t = s.rgb * (1.0 - d.a) + d.rgb * (1.0 - s.a);\n" \
    "    vec3 r;                                            \n" \
    "    r.r = 2.0 * s.r < s.a                              \n" \
    "        ? 2.0 * s.r * d.r + t.r                        \n" \
    "        : s.a * d.a - 2.0 * (d.a - d.r) * (s.a - s.r) + t.r;\n" \
    "    r.g = 2.0 * s.g < s.a                              \n" \
    "        ? 2.0 * s.g * d.g + t.g                        \n" \
    "        : s.a * d.a - 2.0 * (d.a - d.g) * (s.a - s.g) + t.g;\n" \
    "    r.b = 2.0 * s.b < s.a                              \n" \
    "        ? 2.0 * s.b * d.b + t.b                        \n" \
    "        : s.a * d.a - 2.0 * (d.a - d.b) * (s.a - s.b) + t.b;\n" \
    "    return vec4(r, coverage(d.a, s.a));                \n" \
    "}                                                      \n" \
    "float soft_channel(float dst, float src, float da, float sa) {\n" \
    "    float dst_np = da > 0.001 ? dst / da : 0.0;        \n" \
    "    float temp = src * (1.0 - da) + dst * (1.0 - sa);  \n" \
    "    if (2.0 * src < sa)                                \n" \
    "        return dst * (sa + (2.0 * src - sa) * (1.0 - dst_np)) + temp;\n" \
    "    if (4.0 * dst <= da) {                             \n" \
    "        float dst_sq = dst_np * dst_np;                \n" \
    "        float dst_cb = dst_sq * dst_np;                \n" \
    "        return dst * sa + da * (2.0 * src - sa)        \n" \
    "               * (16.0 * dst_cb - 12.0 * dst_sq + 3.0 * dst_np) + temp;\n" \
    "    }                                                  \n" \
    "    return dst * sa + da * (2.0 * src - sa) * (sqrt(dst_np) - dst_np) + temp;\n" \
    "}                                                      \n" \
    "vec4 blend_soft_light(vec4 d, vec4 s) {                \n" \
    "    return vec4(soft_channel(d.r, s.r, d.a, s.a),      \n" \
    "                soft_channel(d.g, s.g, d.a, s.a),      \n" \
    "                soft_channel(d.b, s.b, d.a, s.a),      \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "vec4 blend_difference(vec4 d, vec4 s) {                \n" \
    "    return vec4(s.rgb + d.rgb - 2.0 * min(s.rgb * d.a, d.rgb * s.a),\n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n" \
    "vec4 blend_exclusion(vec4 d, vec4 s) {                 \n" \
    "    return vec4(s.rgb + d.rgb - 2.0 * s.rgb * d.rgb,   \n" \
    "                coverage(d.a, s.a));                   \n" \
    "}                                                      \n"

/* Sets blended from the premultiplied dst and src, for the uniform mode. */
#define PLACEBO_BLEND_SWITCH \
    "switch (mode) {                                       \n" \
    "case 1: blended = blend_destination_over(dst, src); break;\n" \
    "case 2: blended = blend_clear(dst, src); break;       \n" \
    "case 3: blended = blend_source(dst, src); break;      \n" \
    "case 4: blended = blend_destination(dst, src); break; \n" \
    "case 5: blended = blend_source_in(dst, src); break;   \n" \
    "case 6: blended = blend_destination_in(dst, src); break;\n" \
    "case 7: blended = blend_source_out(dst, src); break;  \n" \
    "case 8: blended = blend_destination_out(dst, src); break;\n" \
    "case 9: blended = blend_source_atop(dst, src); break; \n" \
    "case 10: blended = blend_destination_atop(dst, src); break;\n" \
    "case 11: blended = blend_xor(dst, src); break;        \n" \
    "case 12: blended = blend_plus(dst, src); break;       \n" \
    "case 13: blended = blend_multiply(dst, src); break;   \n" \
    "case 14: blended = blend_screen(dst, src); break;     \n" \
    "case 15: blended = blend_overlay(dst, src); break;    \n" \
    "case 16: blended = blend_darken(dst, src); break;     \n" \
    "case 17: blended = blend_lighten(dst, src); break;    \n" \
    "case 18: blended = blend_color_dodge(dst, src); break;\n" \
    "case 19: blended = blend_color_burn(dst, src); break; \n" \
    "case 20: blended = blend_hard_light(dst, src); break; \n" \
    "case 21: blended = blend_soft_light(dst, src); break; \n" \
    "case 22: blended = blend_difference(dst, src); break; \n" \
    "case 23: blended = blend_exclusion(dst, src); break;  \n" \
    "default: blended = blend_source_over(dst, src); break;\n" \
    "}                                                     \n"

#endif /* BLEND_MODES_H */
