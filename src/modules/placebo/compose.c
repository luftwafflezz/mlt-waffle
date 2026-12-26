/*
 * compose.c -- GPU drawing that other modules can borrow from placebo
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

#include "compose_api.h"

#include "blend_modes.h"
#include "color_space.h"
#include "gpu_context.h"
#include "gpu_frame.h"
#include "render_cache.h"
#include "tex_pool.h"
#include "vulkan_frame.h"

#include <framework/mlt_log.h>

#include <libplacebo/dispatch.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/vulkan.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Textures larger than this are not cached: 128 MB of RGBA. */
#define MAX_CACHED_PIXELS ((int64_t) 32 << 20)

enum sampling {
    SAMPLE_NEAREST = 0,
    SAMPLE_BILINEAR = 1, /* with antialiased edges, like QPainter */
    SAMPLE_BICUBIC = 2,  /* Catmull-Rom, keeps moving text sharp */
};

/* Premultiply before filtering, or the hidden color of transparent neighbors
   bleeds into the edges. */
#define SAMPLING_FUNCTIONS \
    "vec4 texel(ivec2 p) {                                  \n" \
    "    p = clamp(p, ivec2(0), textureSize(top_tex, 0) - 1);\n" \
    "    return premultiply(texelFetch(top_tex, p, 0));     \n" \
    "}                                                      \n" \
    "vec4 bilinear(vec2 pt) {                               \n" \
    "    vec2 q = pt - 0.5;                                 \n" \
    "    ivec2 i = ivec2(floor(q));                         \n" \
    "    vec2 f = q - floor(q);                             \n" \
    "    return mix(mix(texel(i), texel(i + ivec2(1, 0)), f.x),\n" \
    "               mix(texel(i + ivec2(0, 1)), texel(i + ivec2(1, 1)), f.x), f.y);\n" \
    "}                                                      \n" \
    "vec4 cubic(float t) {                                  \n" \
    "    return vec4(((-0.5 * t + 1.0) * t - 0.5) * t,      \n" \
    "                (1.5 * t - 2.5) * t * t + 1.0,         \n" \
    "                ((-1.5 * t + 2.0) * t + 0.5) * t,      \n" \
    "                (0.5 * t - 0.5) * t * t);              \n" \
    "}                                                      \n" \
    "vec4 bicubic(vec2 pt) {                                \n" \
    "    vec2 q = pt - 0.5;                                 \n" \
    "    ivec2 i = ivec2(floor(q));                         \n" \
    "    vec4 wx = cubic(q.x - floor(q.x));                 \n" \
    "    vec4 wy = cubic(q.y - floor(q.y));                 \n" \
    "    vec4 sum = vec4(0.0);                              \n" \
    "    for (int y = 0; y < 4; y++)                        \n" \
    "        for (int x = 0; x < 4; x++)                    \n" \
    "            sum += wx[x] * wy[y] * texel(i + ivec2(x - 1, y - 1));\n" \
    "    sum.a = clamp(sum.a, 0.0, 1.0);                    \n" \
    "    return vec4(clamp(sum.rgb, vec3(0.0), vec3(sum.a)), sum.a);\n" \
    "}                                                      \n"

/* One texture may not be bound twice, so there are two variants. */
static const char *k_header = PLACEBO_BLEND_FUNCTIONS SAMPLING_FUNCTIONS;
static const char *k_header_bottom
    = "#define HAS_BOTTOM 1\n" PLACEBO_BLEND_FUNCTIONS SAMPLING_FUNCTIONS;

/* The blended result is mixed in by opacity and by how much of the pixel the
   top image covers, for every mode. For the plain mode this is the same as
   scaling the source. */
#define BODY_BOTTOM \
    "#ifdef HAS_BOTTOM                                      \n" \
    "vec4 dst = premultiply(texelFetch(bottom_tex, ivec2(floor(pos)), 0));\n" \
    "#else                                                  \n" \
    "vec4 dst = premultiply(background);                    \n" \
    "#endif                                                 \n" \
    "vec2 size = vec2(textureSize(top_tex, 0));             \n" \
    "float cover;                                           \n" \
    "vec4 src;                                              \n"

#define BODY_BLEND \
    "vec4 blended;                                          \n" PLACEBO_BLEND_SWITCH \
    "color = unpremultiply(mix(dst, blended, cover * opacity));\n"

static const char *k_body = BODY_BOTTOM
    "if (sampling == 0) {                                   \n"
    "    cover = all(greaterThanEqual(pt, vec2(0.0))) && all(lessThan(pt, size)) ? 1.0 : 0.0;\n"
    "    src = texel(ivec2(floor(pt)));                     \n"
    "} else {                                               \n"
    "    vec2 lo = clamp(pt / slope + 0.5, 0.0, 1.0);       \n"
    "    vec2 hi = clamp((size - pt) / slope + 0.5, 0.0, 1.0);\n"
    "    cover = lo.x * lo.y * hi.x * hi.y;                 \n"
    "    src = sampling == 2 ? bicubic(pt) : bilinear(pt);  \n"
    "}                                                      \n" BODY_BLEND;

static const char *k_blur_body = BODY_BOTTOM
    "src = vec4(0.0);                                       \n"
    "for (int i = 0; i < count; i++) {                      \n"
    "    vec2 pt = vec2(dot(to_x[i], vec3(pos, 1.0)), dot(to_y[i], vec3(pos, 1.0)));\n"
    "    if (sampling == 0) {                               \n"
    "        if (all(greaterThanEqual(pt, vec2(0.0))) && all(lessThan(pt, size)))\n"
    "            src += texel(ivec2(floor(pt)));            \n"
    "        continue;                                      \n"
    "    }                                                  \n"
    "    vec2 slope = max(vec2(length(to_x[i].xy), length(to_y[i].xy)), vec2(1e-6));\n"
    "    vec2 lo = clamp(pt / slope + 0.5, 0.0, 1.0);       \n"
    "    vec2 hi = clamp((size - pt) / slope + 0.5, 0.0, 1.0);\n"
    "    float part = lo.x * lo.y * hi.x * hi.y;            \n"
    "    if (part > 0.0)                                    \n"
    "        src += part * bilinear(pt);                    \n"
    "}                                                      \n"
    "src /= float(count);                                   \n"
    "cover = all(greaterThan(pos, box.xy)) && all(lessThan(pos, box.zw)) ? 1.0 : 0.0;\n" BODY_BLEND;

/* The arithmetic is that of transition luma, so that the preview matches a render. */
static const char *k_mix_body
    = "ivec2 p = ivec2(floor(pos));                           \n"
      "vec4 a = texelFetch(from_tex, p, 0);                   \n"
      "vec4 b = texelFetch(to_tex, p, 0);                     \n"
      "#ifdef HAS_MAP                                         \n"
      "ivec2 map_size = textureSize(map_tex, 0);              \n"
      "ivec2 advance = (map_size << 16) / textureSize(from_tex, 0);\n"
      "int fields = interlaced != 0 ? 2 : 1;                  \n"
      "int field = p.y % fields;                              \n"
      "ivec2 m = ivec2((p.x * advance.x) >> 16,               \n"
      "                (((field << 16) + (p.y / fields) * advance.y) >> 16) * fields);\n"
      "vec2 bytes = round(texelFetch(map_tex, min(m, map_size - 1), 0).rg * 255.0);\n"
      "int start = int(bytes.r) * 256 + int(bytes.g);         \n"
      "int now = field == 0 ? position0 : position1;          \n"
      "float value = 0.0;                                     \n"
      "if (now >= start + softness) {                         \n"
      "    value = 1.0;                                       \n"
      "} else if (now >= start) {                             \n"
      "    value = float(now - start) / float(softness);      \n"
      "    value = value * value * (3.0 - 2.0 * value);       \n"
      "}                                                      \n"
      "#else                                                  \n"
      "float value = float(position0) / 65536.0;              \n"
      "#endif                                                 \n"
      "float part = value * b.a;                              \n"
      "float alpha;                                           \n"
      "if (alpha_over != 0) {                                 \n"
      "    alpha = part + (1.0 - value) * a.a;                \n"
      "    if (alpha > 0.0)                                   \n"
      "        part /= alpha;                                 \n"
      "} else {                                               \n"
      "#ifdef HAS_MAP                                         \n"
      "    alpha = min((inverted != 0 ? b.a : a.a) + part, 1.0);\n"
      "#else                                                  \n"
      "    alpha = float(int(round(a.a * 255.0)) | min(int(part * 256.0), 255)) / 255.0;\n"
      "#endif                                                 \n"
      "}                                                      \n"
      "color = vec4(mix(a.rgb, b.rgb, part), alpha);          \n";

/* Draw a shader over the whole target. It gets the pixel position in pos. */
static int run_shader(pl_gpu gpu,
                      pl_tex target,
                      const char *header,
                      const char *body,
                      const char *description,
                      const struct pl_shader_desc *descs,
                      int desc_count,
                      const struct pl_shader_var *vars,
                      int var_count)
{
    pl_dispatch dispatch = placebo_dispatch_get();
    pl_fmt vec2_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    const float w = target->params.w;
    const float h = target->params.h;
    const float corners[4][2] = {{0, 0}, {w, 0}, {0, h}, {w, h}};

    if (!dispatch || !vec2_fmt)
        return 1;
    struct pl_shader_va attrib = {
        .attr = {.name = "pos", .fmt = vec2_fmt},
        .data = {corners[0], corners[1], corners[2], corners[3]},
    };
    struct pl_custom_shader custom = {
        .header = header,
        .body = body,
        .description = description,
        .input = PL_SHADER_SIG_NONE,
        .output = PL_SHADER_SIG_COLOR,
        .descriptors = descs,
        .num_descriptors = desc_count,
        .variables = vars,
        .num_variables = var_count,
        .vertex_attribs = &attrib,
        .num_vertex_attribs = 1,
    };
    pl_shader shader = pl_dispatch_begin(dispatch);

    if (!pl_shader_custom(shader, &custom)) {
        pl_dispatch_abort(dispatch, &shader);
        return 1;
    }
    return pl_dispatch_finish(dispatch, pl_dispatch_params(.shader = &shader, .target = target))
               ? 0
               : 1;
}

static int draw(pl_gpu gpu,
                pl_tex bottom,
                const float background[4],
                pl_tex top,
                pl_tex target,
                const double m[6],
                float opacity,
                int mode,
                int sampling)
{
    pl_dispatch dispatch = placebo_dispatch_get();
    pl_fmt vec2_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    const float w = target->params.w;
    const float h = target->params.h;
    const float corners[4][2] = {{0, 0}, {w, 0}, {0, h}, {w, h}};
    float points[4][2];
    float slope[2] = {hypot(m[0], m[2]), hypot(m[1], m[3])};
    int i;

    if (!dispatch || !vec2_fmt)
        return 1;
    for (i = 0; i < 4; i++) {
        points[i][0] = m[0] * corners[i][0] + m[2] * corners[i][1] + m[4];
        points[i][1] = m[1] * corners[i][0] + m[3] * corners[i][1] + m[5];
    }
    for (i = 0; i < 2; i++) {
        if (!(slope[i] > 1e-6f))
            slope[i] = 1e-6f;
    }

    struct pl_shader_desc descs[2] = {
        {.desc = {.name = "top_tex", .type = PL_DESC_SAMPLED_TEX}, .binding = {.object = top}},
        {.desc = {.name = "bottom_tex", .type = PL_DESC_SAMPLED_TEX}, .binding = {.object = bottom}},
    };
    struct pl_shader_va attribs[2] = {
        {.attr = {.name = "pos", .fmt = vec2_fmt},
         .data = {corners[0], corners[1], corners[2], corners[3]}},
        {.attr = {.name = "pt", .fmt = vec2_fmt},
         .data = {points[0], points[1], points[2], points[3]}},
    };
    struct pl_shader_var vars[] = {
        {.var = pl_var_int("mode"), .data = &mode, .dynamic = true},
        {.var = pl_var_int("sampling"), .data = &sampling, .dynamic = true},
        {.var = pl_var_float("opacity"), .data = &opacity, .dynamic = true},
        {.var = pl_var_vec2("slope"), .data = slope, .dynamic = true},
        {.var = pl_var_vec4("background"), .data = background, .dynamic = true},
    };
    struct pl_custom_shader custom = {
        .header = bottom ? k_header_bottom : k_header,
        .body = k_body,
        .description = "placebo.compose",
        .input = PL_SHADER_SIG_NONE,
        .output = PL_SHADER_SIG_COLOR,
        .descriptors = descs,
        .num_descriptors = bottom ? 2 : 1,
        .variables = vars,
        .num_variables = sizeof(vars) / sizeof(vars[0]),
        .vertex_attribs = attribs,
        .num_vertex_attribs = 2,
    };
    pl_shader shader = pl_dispatch_begin(dispatch);

    if (!pl_shader_custom(shader, &custom)) {
        pl_dispatch_abort(dispatch, &shader);
        return 1;
    }
    return pl_dispatch_finish(dispatch, pl_dispatch_params(.shader = &shader, .target = target))
               ? 0
               : 1;
}

/* The straight RGBA texture of a GPU image, with its stored values. width and
   height are the size it must have, or 0 for its own size. *owned is set when
   the caller has to recycle it. Needs the render lock. */
static pl_tex resolve(
    pl_gpu gpu, const uint8_t *image, mlt_image_format format, int width, int height, int *owned)
{
    struct pl_frame src = {0};
    struct pl_frame dst;
    pl_tex tex = NULL;
    int mapped = 0;
    int error;

    *owned = 0;
    if (format == mlt_image_private) {
        tex = placebo_image_get_tex(image);
        if (!tex || !tex->params.sampleable
            || ((!width || tex->params.w == width) && (!height || tex->params.h == height)))
            return tex && tex->params.sampleable ? tex : NULL;
    }
    if (!placebo_map_source(gpu, image, format == mlt_image_vulkan, NULL, &src, &mapped))
        return NULL;
    if (!width || !height) {
        /* Only a decoded image gets here, and it may be stored on its side. */
        const mlt_vulkan_image *vulkan = (const mlt_vulkan_image *) image;
        int sideways = vulkan->rotation == 90 || vulkan->rotation == 270;
        int w = vulkan->width - vulkan->crop_left - vulkan->crop_right;
        int h = vulkan->height - vulkan->crop_top - vulkan->crop_bottom;
        width = sideways ? h : w;
        height = sideways ? w : h;
    }
    tex = placebo_tex_acquire_work(gpu,
                                   width,
                                   height,
                                   placebo_rgba8_format(gpu),
                                   PLACEBO_TEX_BLIT_DST);
    if (tex) {
        /* Same color space on both sides, so only YUV becomes RGB. */
        dst = placebo_rgba_frame(tex, &src.color);
        error = placebo_render_fast(PLACEBO_SITE_TRANSITION, &src, &dst);
        if (error)
            placebo_tex_recycle(gpu, &tex);
        else
            *owned = 1;
    }
    placebo_unmap_source(gpu, &src, mapped);
    return tex;
}

/* A placebo filter that pulls this frame takes the texture itself. Only the
   last image, for the caller outside, is exported. */
static mlt_image_format published_format(mlt_frame frame, mlt_image_format requested)
{
    return placebo_frame_request(frame, requested) == PLACEBO_REQUEST_EXTERNAL ? mlt_image_vulkan
                                                                               : mlt_image_private;
}

static void recycle(pl_gpu gpu, pl_tex tex)
{
    placebo_render_lock();
    placebo_tex_recycle(gpu, &tex);
    placebo_render_unlock();
}

static int publish(mlt_frame frame,
                   pl_tex tex,
                   mlt_image_format requested,
                   mlt_color_trc trc,
                   uint8_t **image,
                   mlt_image_format *format)
{
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    int width = tex->params.w;
    int height = tex->params.h;

    if (placebo_frame_publish_tex(frame, tex, published_format(frame, requested), image, format, trc))
        return 1;
    mlt_properties_set_int(properties, "width", width);
    mlt_properties_set_int(properties, "height", height);
    mlt_properties_set_int(properties, "full_range", 1);
    mlt_properties_clear(properties, "alpha");
    return 0;
}

static int compose_wanted(mlt_frame frame, mlt_image_format format)
{
    pl_gpu gpu;

    if (placebo_frame_request(frame, format) == PLACEBO_REQUEST_NONE)
        return 0;
    gpu = placebo_gpu_peek();
    return gpu && pl_vulkan_get(gpu) && placebo_rgba8_format(gpu);
}

static int compose_get_image(
    mlt_frame frame, uint8_t **image, mlt_image_format *format, int *width, int *height)
{
    *format = mlt_image_vulkan;
    mlt_frame_set_resize_alpha(frame, 1, 0);
    if (placebo_frame_get_gpu_image(frame, image, format, width, height, 0))
        return 1;
    return !placebo_frame_is_tex(frame, *format) && !placebo_frame_is_vulkan(frame, *format);
}

static int image_is_opaque(const uint8_t *image, mlt_image_format format)
{
    if (format == mlt_image_vulkan)
        return !((const mlt_vulkan_image *) image)->alpha;
    return format == mlt_image_private && placebo_tex_is_opaque(placebo_image_get_tex(image));
}

static int compose_is_opaque(const uint8_t *image, mlt_image_format format)
{
    int opaque;

    placebo_render_lock();
    opaque = image_is_opaque(image, format);
    placebo_render_unlock();
    return opaque;
}

static int compose_adopt(mlt_frame dst,
                         mlt_frame src,
                         mlt_image_format requested,
                         uint8_t **image,
                         mlt_image_format *format)
{
    pl_tex tex;
    int shared;

    /* The frame that owns a Vulkan image outlives this one's use of it. */
    if (*format != mlt_image_private)
        return *format != mlt_image_vulkan;
    tex = placebo_image_get_tex(*image);
    placebo_render_lock();
    shared = placebo_tex_ref(tex);
    placebo_render_unlock();
    if (!shared)
        return 1;
    mlt_color_trc trc = placebo_frame_color_trc(src, *image, *format);
    mlt_frame_set_image(src, NULL, 0, NULL);
    return publish(dst, tex, requested, trc, image, format);
}

/* Whether a blend mode never lowers the coverage of what is below */
static int keeps_coverage(int mode)
{
    return mode <= 1 || mode == 4 || mode == 9 || mode >= 12;
}

static int compose_composite(mlt_frame frame,
                             const uint8_t *bottom,
                             mlt_image_format bottom_format,
                             const float background[4],
                             const uint8_t *top,
                             mlt_image_format top_format,
                             int width,
                             int height,
                             const double to_top[6],
                             double opacity,
                             int mode,
                             int smooth,
                             mlt_image_format requested,
                             uint8_t **image,
                             mlt_image_format *format)
{
    static const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
    pl_gpu gpu = placebo_gpu_get();
    struct pl_color_space color;
    pl_fmt fmt = NULL;
    pl_tex bottom_tex = NULL;
    pl_tex top_tex = NULL;
    pl_tex target = NULL;
    int bottom_owned = 0;
    int top_owned = 0;
    int error = 1;
    mlt_color_trc trc = placebo_frame_color_trc(frame,
                                                bottom ? bottom : top,
                                                bottom ? bottom_format : top_format);

    if (!gpu || !top || width < 1 || height < 1)
        return 1;
    if (mode < 0 || mode > 23)
        mode = 0;
    placebo_output_format(gpu, frame, requested, &color, &fmt);
    placebo_render_lock();
    if (bottom)
        bottom_tex = resolve(gpu, bottom, bottom_format, width, height, &bottom_owned);
    top_tex = resolve(gpu, top, top_format, 0, 0, &top_owned);
    if (fmt && top_tex && (bottom_tex || !bottom))
        target = placebo_acquire_output(gpu, width, height, fmt, requested, PLACEBO_TEX_BLIT_DST);
    if (target) {
        error = draw(gpu,
                     bottom_tex,
                     background ? background : transparent,
                     top_tex,
                     target,
                     to_top,
                     opacity,
                     mode,
                     smooth ? SAMPLE_BILINEAR : SAMPLE_NEAREST);
        int below = bottom ? image_is_opaque(bottom, bottom_format)
                           : background && background[3] >= 1.f;
        placebo_tex_set_opaque(target, keeps_coverage(mode) && below);
    }
    if (bottom_owned)
        placebo_tex_recycle(gpu, &bottom_tex);
    if (top_owned)
        placebo_tex_recycle(gpu, &top_tex);
    if (error && target)
        placebo_tex_recycle(gpu, &target);
    placebo_render_unlock();
    if (error) {
        mlt_log_error(NULL, "[placebo] Failed to draw %dx%d on the GPU\n", width, height);
        return 1;
    }
    return publish(frame, target, requested, trc, image, format);
}

static int compose_composite_blur(mlt_frame frame,
                                  const float background[4],
                                  const uint8_t *top,
                                  mlt_image_format top_format,
                                  int width,
                                  int height,
                                  const double (*to_top)[6],
                                  int count,
                                  const int box[4],
                                  double opacity,
                                  int mode,
                                  int smooth,
                                  mlt_image_format requested,
                                  uint8_t **image,
                                  mlt_image_format *format)
{
    pl_gpu gpu = placebo_gpu_get();
    struct pl_color_space color;
    pl_fmt fmt = NULL;
    pl_tex top_tex;
    pl_tex target = NULL;
    int top_owned = 0;
    int error = 1;
    int i;
    float to_x[PLACEBO_COMPOSE_MAX_BLUR][3] = {{0}};
    float to_y[PLACEBO_COMPOSE_MAX_BLUR][3] = {{0}};
    const float bounds[4] = {box[0], box[1], box[2], box[3]};
    const float opacity_value = opacity;
    const int sampling = smooth ? SAMPLE_BILINEAR : SAMPLE_NEAREST;

    if (!gpu || !top || width < 1 || height < 1 || count < 1 || count > PLACEBO_COMPOSE_MAX_BLUR)
        return 1;
    if (mode < 0 || mode > 23)
        mode = 0;
    for (i = 0; i < count; i++) {
        to_x[i][0] = to_top[i][0];
        to_x[i][1] = to_top[i][2];
        to_x[i][2] = to_top[i][4];
        to_y[i][0] = to_top[i][1];
        to_y[i][1] = to_top[i][3];
        to_y[i][2] = to_top[i][5];
    }
    mlt_color_trc trc = placebo_frame_color_trc(frame, top, top_format);
    placebo_output_format(gpu, frame, requested, &color, &fmt);
    placebo_render_lock();
    top_tex = resolve(gpu, top, top_format, 0, 0, &top_owned);
    if (fmt && top_tex)
        target = placebo_acquire_output(gpu, width, height, fmt, requested, PLACEBO_TEX_BLIT_DST);
    if (target) {
        struct pl_var x_var = pl_var_vec3("to_x");
        struct pl_var y_var = pl_var_vec3("to_y");
        x_var.dim_a = y_var.dim_a = PLACEBO_COMPOSE_MAX_BLUR;
        struct pl_shader_desc desc = {
            .desc = {.name = "top_tex", .type = PL_DESC_SAMPLED_TEX},
            .binding = {.object = top_tex},
        };
        struct pl_shader_var vars[] = {
            {.var = x_var, .data = to_x, .dynamic = true},
            {.var = y_var, .data = to_y, .dynamic = true},
            {.var = pl_var_vec4("box"), .data = bounds, .dynamic = true},
            {.var = pl_var_vec4("background"), .data = background, .dynamic = true},
            {.var = pl_var_int("count"), .data = &count, .dynamic = true},
            {.var = pl_var_int("mode"), .data = &mode, .dynamic = true},
            {.var = pl_var_int("sampling"), .data = &sampling, .dynamic = true},
            {.var = pl_var_float("opacity"), .data = &opacity_value, .dynamic = true},
        };
        error = run_shader(gpu,
                           target,
                           k_header,
                           k_blur_body,
                           "placebo.compose blur",
                           &desc,
                           1,
                           vars,
                           sizeof(vars) / sizeof(vars[0]));
        placebo_tex_set_opaque(target, keeps_coverage(mode) && background[3] >= 1.f);
    }
    if (top_owned)
        placebo_tex_recycle(gpu, &top_tex);
    if (error && target)
        placebo_tex_recycle(gpu, &target);
    placebo_render_unlock();
    if (error) {
        mlt_log_error(NULL, "[placebo] Failed to draw a blur on the GPU\n");
        return 1;
    }
    return publish(frame, target, requested, trc, image, format);
}

static int compose_mix(mlt_frame frame,
                       const uint8_t *from,
                       mlt_image_format from_format,
                       const uint8_t *to,
                       mlt_image_format to_format,
                       int width,
                       int height,
                       const placebo_compose_mix *params,
                       mlt_image_format requested,
                       uint8_t **image,
                       mlt_image_format *format)
{
    pl_gpu gpu = placebo_gpu_get();
    struct pl_color_space color;
    pl_fmt fmt = NULL;
    pl_tex from_tex;
    pl_tex to_tex;
    pl_tex target = NULL;
    int from_owned = 0;
    int to_owned = 0;
    int error = 1;

    if (!gpu || !from || !to || width < 1 || height < 1)
        return 1;
    mlt_color_trc trc = placebo_frame_color_trc(frame, from, from_format);
    placebo_output_format(gpu, frame, requested, &color, &fmt);
    placebo_render_lock();
    from_tex = resolve(gpu, from, from_format, width, height, &from_owned);
    to_tex = resolve(gpu, to, to_format, width, height, &to_owned);
    /* One texture may not be bound twice. */
    if (fmt && from_tex && to_tex && from_tex != to_tex)
        target = placebo_acquire_output(gpu, width, height, fmt, requested, PLACEBO_TEX_BLIT_DST);
    if (target) {
        struct pl_shader_desc descs[3] = {
            {.desc = {.name = "from_tex", .type = PL_DESC_SAMPLED_TEX},
             .binding = {.object = from_tex}},
            {.desc = {.name = "to_tex", .type = PL_DESC_SAMPLED_TEX}, .binding = {.object = to_tex}},
            {.desc = {.name = "map_tex", .type = PL_DESC_SAMPLED_TEX},
             .binding = {.object = params->map}},
        };
        struct pl_shader_var vars[] = {
            {.var = pl_var_int("position0"), .data = &params->position[0], .dynamic = true},
            {.var = pl_var_int("position1"), .data = &params->position[1], .dynamic = true},
            {.var = pl_var_int("softness"), .data = &params->softness, .dynamic = true},
            {.var = pl_var_int("interlaced"), .data = &params->interlaced, .dynamic = true},
            {.var = pl_var_int("alpha_over"), .data = &params->alpha_over, .dynamic = true},
            {.var = pl_var_int("inverted"), .data = &params->inverted, .dynamic = true},
        };
        error = run_shader(gpu,
                           target,
                           params->map ? "#define HAS_MAP 1\n" : "",
                           k_mix_body,
                           "placebo.compose mix",
                           descs,
                           params->map ? 3 : 2,
                           vars,
                           sizeof(vars) / sizeof(vars[0]));
        placebo_tex_set_opaque(target,
                               image_is_opaque(from, from_format) && image_is_opaque(to, to_format));
    }
    if (from_owned)
        placebo_tex_recycle(gpu, &from_tex);
    if (to_owned)
        placebo_tex_recycle(gpu, &to_tex);
    if (error && target)
        placebo_tex_recycle(gpu, &target);
    placebo_render_unlock();
    if (error) {
        mlt_log_error(NULL, "[placebo] Failed to mix two images on the GPU\n");
        return 1;
    }
    return publish(frame, target, requested, trc, image, format);
}

static void *compose_texture_new(const uint8_t *rgba, int width, int height)
{
    pl_gpu gpu = placebo_gpu_get();
    pl_fmt fmt = gpu ? placebo_rgba8_format(gpu) : NULL;
    struct mlt_image_s pixels;
    pl_tex tex;
    int opaque;

    if (!fmt || !rgba || width < 1 || height < 1 || width > (int) gpu->limits.max_tex_2d_dim
        || height > (int) gpu->limits.max_tex_2d_dim
        || (int64_t) width * height > MAX_CACHED_PIXELS)
        return NULL;
    mlt_image_set_values(&pixels, (void *) rgba, mlt_image_rgba, width, height);
    opaque = mlt_image_is_opaque(&pixels);
    placebo_render_lock();
    tex = placebo_tex_acquire(gpu,
                              pl_tex_params(.w = width,
                                            .h = height,
                                            .format = fmt,
                                            .sampleable = true,
                                            .renderable = true,
                                            .blit_src = !!(fmt->caps & PL_FMT_CAP_BLITTABLE),
                                            .host_writable = true, ));
    if (tex
        && !pl_tex_upload(gpu,
                          pl_tex_transfer_params(.tex = tex,
                                                 .row_pitch = (size_t) width * 4,
                                                 .ptr = (void *) rgba, )))
        placebo_tex_recycle(gpu, &tex);
    if (tex)
        placebo_tex_set_opaque(tex, opaque);
    placebo_render_unlock();
    return (void *) tex;
}

static void compose_texture_free(void *texture)
{
    if (texture)
        recycle(placebo_gpu_peek(), (pl_tex) texture);
}

static int compose_texture_publish(mlt_frame frame,
                                   void *texture,
                                   double x,
                                   double y,
                                   int width,
                                   int height,
                                   mlt_image_format requested,
                                   uint8_t **image,
                                   mlt_image_format *format)
{
    static const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
    pl_gpu gpu = placebo_gpu_get();
    pl_tex tex = (pl_tex) texture;
    pl_tex target;
    mlt_color_trc trc = placebo_frame_color_trc(frame, NULL, mlt_image_rgba);

    if (!gpu || !tex)
        return 1;
    /* Hundredths of a pixel do not show, and whole steps copy exactly. */
    if (fabs(x - rint(x)) < 0.01)
        x = rint(x);
    if (fabs(y - rint(y)) < 0.01)
        y = rint(y);
    placebo_render_lock();
    if (x == 0.0 && y == 0.0 && width == tex->params.w && height == tex->params.h) {
        int shared = placebo_tex_ref(tex);
        placebo_render_unlock();
        return shared ? publish(frame, tex, requested, trc, image, format) : 1;
    }
    target = placebo_tex_acquire_work(gpu, width, height, tex->params.format, PLACEBO_TEX_BLIT_DST);
    if (target) {
        const double shift[6] = {1, 0, 0, 1, x, y};
        int whole = x == rint(x) && y == rint(y);
        if (draw(gpu,
                 NULL,
                 transparent,
                 tex,
                 target,
                 shift,
                 1.f,
                 3,
                 whole ? SAMPLE_NEAREST : SAMPLE_BICUBIC))
            placebo_tex_recycle(gpu, &target);
    }
    placebo_render_unlock();
    return target ? publish(frame, target, requested, trc, image, format) : 1;
}

static int compose_color(mlt_frame frame,
                         mlt_color color,
                         int width,
                         int height,
                         mlt_image_format requested,
                         uint8_t **image,
                         mlt_image_format *format)
{
    /* Nearly always the black under the lowest track, so one is enough. */
    static pl_gpu s_gpu;
    static pl_tex s_tex;
    static mlt_color s_color;
    pl_gpu gpu = placebo_gpu_get();
    pl_fmt fmt = gpu ? placebo_rgba8_format(gpu) : NULL;
    pl_tex tex;

    if (!fmt || width < 1 || height < 1)
        return 1;
    placebo_render_lock();
    if (s_gpu != gpu) {
        s_gpu = gpu;
        s_tex = NULL;
    }
    if (!s_tex || s_tex->params.w != width || s_tex->params.h != height || s_color.r != color.r
        || s_color.g != color.g || s_color.b != color.b || s_color.a != color.a) {
        if (s_tex)
            placebo_tex_recycle(gpu, &s_tex);
        s_tex = placebo_tex_acquire_work(gpu, width, height, fmt, PLACEBO_TEX_BLIT_DST);
        if (s_tex) {
            const float rgba[4]
                = {color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f};
            pl_tex_clear(gpu, s_tex, rgba);
            placebo_tex_set_opaque(s_tex, color.a == 255);
            s_color = color;
        }
    }
    tex = s_tex;
    if (tex && !placebo_tex_ref(tex))
        tex = NULL;
    placebo_render_unlock();
    return tex ? publish(frame, tex, requested, mlt_color_trc_iec61966_2_1, image, format) : 1;
}

#define MAX_PARAMS 16

static const char *k_effect_header
    = "#define P0 params0.x\n#define P1 params0.y\n#define P2 params0.z\n#define P3 params0.w\n"
      "#define P4 params1.x\n#define P5 params1.y\n#define P6 params1.z\n#define P7 params1.w\n"
      "#define P8 params2.x\n#define P9 params2.y\n#define P10 params2.z\n#define P11 params2.w\n"
      "#define P12 params3.x\n#define P13 params3.y\n#define P14 params3.z\n#define P15 params3.w\n"
      "#define seed uint(seed_bits)\n"
      "#define size textureSize(source_tex, 0)\n"
      "vec4 source(ivec2 p) { return texelFetch(source_tex, p, 0); }\n";

static int run_effect(pl_gpu gpu,
                      pl_tex source,
                      pl_tex target,
                      const char *header,
                      const float params[MAX_PARAMS],
                      int seed,
                      int pass)
{
    struct pl_shader_desc desc = {
        .desc = {.name = "source_tex", .type = PL_DESC_SAMPLED_TEX},
        .binding = {.object = source},
    };
    struct pl_shader_var vars[] = {
        {.var = pl_var_vec4("params0"), .data = params, .dynamic = true},
        {.var = pl_var_vec4("params1"), .data = params + 4, .dynamic = true},
        {.var = pl_var_vec4("params2"), .data = params + 8, .dynamic = true},
        {.var = pl_var_vec4("params3"), .data = params + 12, .dynamic = true},
        {.var = pl_var_int("seed_bits"), .data = &seed, .dynamic = true},
        {.var = pl_var_int("pass"), .data = &pass, .dynamic = true},
    };
    return run_shader(gpu,
                      target,
                      header,
                      "color = effect(ivec2(floor(pos)));\n",
                      "placebo.effect",
                      &desc,
                      1,
                      vars,
                      sizeof(vars) / sizeof(vars[0]));
}

static int compose_shader(mlt_frame frame,
                          const char *glsl,
                          int passes,
                          const float *params,
                          int param_count,
                          unsigned int seed,
                          int keeps_opaque,
                          mlt_image_format requested,
                          uint8_t **image,
                          mlt_image_format *format)
{
    pl_gpu gpu = placebo_gpu_get();
    float values[MAX_PARAMS] = {0};
    struct pl_color_space color;
    pl_fmt fmt = NULL;
    pl_tex source;
    int owned = 0;
    int error = 1;
    int pass;
    mlt_color_trc trc;

    if (!gpu || !glsl || !image || !*image || param_count > MAX_PARAMS)
        return 1;
    size_t length = strlen(k_effect_header) + strlen(glsl) + 1;
    char *header = malloc(length);
    if (!header)
        return 1;
    snprintf(header, length, "%s%s", k_effect_header, glsl);
    for (pass = 0; pass < param_count; pass++)
        values[pass] = params[pass];
    trc = placebo_frame_color_trc(frame, *image, *format);
    placebo_output_format(gpu, frame, requested, &color, &fmt);

    placebo_render_lock();
    int opaque = keeps_opaque && image_is_opaque(*image, *format);
    source = resolve(gpu, *image, *format, 0, 0, &owned);
    for (pass = 0; source && fmt && pass < passes; pass++) {
        pl_tex target = placebo_tex_acquire_work(gpu,
                                                 source->params.w,
                                                 source->params.h,
                                                 fmt,
                                                 PLACEBO_TEX_BLIT_DST);
        error = !target || run_effect(gpu, source, target, header, values, (int) seed, pass);
        if (owned)
            placebo_tex_recycle(gpu, &source);
        source = target;
        owned = target != NULL;
        if (error)
            break;
    }
    if (error && owned)
        placebo_tex_recycle(gpu, &source);
    if (!error)
        placebo_tex_set_opaque(source, opaque);
    placebo_render_unlock();
    free(header);
    if (error) {
        mlt_log_error(NULL, "[placebo] Failed to run an effect on the GPU\n");
        return 1;
    }
    return publish(frame, source, requested, trc, image, format);
}

const placebo_compose placebo_compose_table = {
    .wanted = compose_wanted,
    .get_image = compose_get_image,
    .is_opaque = compose_is_opaque,
    .adopt = compose_adopt,
    .composite = compose_composite,
    .texture_new = compose_texture_new,
    .texture_free = compose_texture_free,
    .texture_publish = compose_texture_publish,
    .color = compose_color,
    .shader = compose_shader,
    .composite_blur = compose_composite_blur,
    .mix = compose_mix,
    .release = placebo_frame_release_image,
};
