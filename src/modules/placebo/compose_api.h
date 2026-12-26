/*
 * compose_api.h -- GPU drawing that other modules can borrow from placebo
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

#ifndef PLACEBO_COMPOSE_API_H
#define PLACEBO_COMPOSE_API_H

#include <framework/mlt.h>

/* A service whose reference implementation works on CPU pixels can use this
   table to give the same result on the GPU, for a caller that asked for a GPU
   image. A caller that asks for a CPU format, such as a render, never gets here.
   The placebo module publishes the table on mlt_global_properties(), so the
   other modules need no libplacebo. This header needs only the framework.

   Colors are blended as stored, with no conversion between transfer curves or
   primaries, because that is what the CPU implementations do. */

#define PLACEBO_COMPOSE_PROPERTY "placebo.compose"

/* The most pictures that composite_blur averages */
#define PLACEBO_COMPOSE_MAX_BLUR 64

typedef struct
{
    /* From texture_new, or NULL for a dissolve. Says when each pixel changes: red
       is the high byte and green the low byte of a 16-bit value. It is not
       filtered. */
    void *map;
    /* How far the change is, 0 to 65536. With a map this goes up to 65536 plus
       softness, and there is one for the even and one for the odd rows. */
    int position[2];
    int softness;
    int interlaced;
    /* Weigh the colors by their alpha too, instead of only covering "from" */
    int alpha_over;
    /* The alpha that is covered is that of "to" */
    int inverted;
} placebo_compose_mix;

typedef struct placebo_compose_s
{
    /* Non-zero when the caller of get_image on this frame wants a GPU image in
       this format and a Vulkan GPU is running. */
    int (*wanted)(mlt_frame frame, mlt_image_format format);

    /* mlt_frame_get_image for a GPU image. Padding added to fit the picture is
       transparent. Returns non-zero on failure or when the image is not on the
       GPU; *image and *format then hold what there is, *image may be NULL. */
    int (*get_image)(
        mlt_frame frame, uint8_t **image, mlt_image_format *format, int *width, int *height);

    /* Non-zero when no pixel of the GPU image is known to be transparent. */
    int (*is_opaque)(const uint8_t *image, mlt_image_format format);

    /* Make the GPU image of src the image of dst. requested is the format that
       the caller of get_image on dst asked for. Returns 0 on success. */
    int (*adopt)(mlt_frame dst,
                 mlt_frame src,
                 mlt_image_format requested,
                 uint8_t **image,
                 mlt_image_format *format);

    /* Draw top over bottom into a new width x height image of the frame. bottom
       may be NULL, then background (straight RGBA) is used. to_top maps a point
       of the output to a point of the top image, both in pixels:
         tx = to_top[0] * x + to_top[2] * y + to_top[4]
         ty = to_top[1] * x + to_top[3] * y + to_top[5]
       mode is a QPainter::CompositionMode. smooth selects bilinear sampling with
       antialiased edges, as QPainter does. Returns 0 on success; on failure the
       images are untouched. */
    int (*composite)(mlt_frame frame,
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
                     mlt_image_format *format);

    /* Upload straight RGBA pixels into a texture that several frames can share.
       Returns NULL on failure, also when the size exceeds the GPU's limit. */
    void *(*texture_new)(const uint8_t *rgba, int width, int height);
    void (*texture_free)(void *texture);

    /* Make a width x height part of the texture, starting at x, y, the image of
       the frame. The whole texture is shared, not copied. Returns 0 on success. */
    int (*texture_publish)(mlt_frame frame,
                           void *texture,
                           double x,
                           double y,
                           int width,
                           int height,
                           mlt_image_format requested,
                           uint8_t **image,
                           mlt_image_format *format);

    /* Make a plain color the image of the frame. Returns 0 on success. */
    int (*color)(mlt_frame frame,
                 mlt_color color,
                 int width,
                 int height,
                 mlt_image_format requested,
                 uint8_t **image,
                 mlt_image_format *format);

    /* Run an effect on a GPU image of the frame, *image, and replace it. glsl
       defines vec4 effect(ivec2 p), which returns the straight RGBA of the
       pixel at p. It can use:
         vec4 source(ivec2 p)  a pixel of the image, or in a later pass of what
                               the pass before it returned; p has to be inside
         ivec2 size            size of the image in pixels
         int pass              0 in the first pass
         uint seed             for noise that changes with every frame
         float P0 .. P15       params
       keeps_opaque says that an image without transparency stays so. Returns 0
       on success; on failure *image is untouched. */
    int (*shader)(mlt_frame frame,
                  const char *glsl,
                  int passes,
                  const float *params,
                  int param_count,
                  unsigned int seed,
                  int keeps_opaque,
                  mlt_image_format requested,
                  uint8_t **image,
                  mlt_image_format *format);

    /* As composite over a plain background, but top is the average of count
       pictures, each with its own to_top. The average counts as covering the
       pixels from box[0], box[1] up to but not including box[2], box[3]. */
    int (*composite_blur)(mlt_frame frame,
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
                          mlt_image_format *format);

    /* Go from one image to another of the same size, as transition luma does.
       The result becomes the image of the frame. Returns 0 on success; on failure
       the images are untouched. */
    int (*mix)(mlt_frame frame,
               const uint8_t *from,
               mlt_image_format from_format,
               const uint8_t *to,
               mlt_image_format to_format,
               int width,
               int height,
               const placebo_compose_mix *params,
               mlt_image_format requested,
               uint8_t **image,
               mlt_image_format *format);

    /* Give the GPU image of a frame back early, when nothing will read it any
       more. Otherwise it is kept until the output frame has been shown. */
    void (*release)(mlt_frame frame);
} placebo_compose;

/* The table when this caller wants a GPU image, else NULL. */
static inline const placebo_compose *placebo_compose_wanted(mlt_frame frame, mlt_image_format format)
{
    if (format != mlt_image_vulkan && format != mlt_image_private)
        return NULL;
    const placebo_compose *compose = (const placebo_compose *)
        mlt_properties_get_data(mlt_global_properties(), PLACEBO_COMPOSE_PROPERTY, NULL);
    return compose && compose->wanted(frame, format) ? compose : NULL;
}

/* Run a simple effect on the GPU, if the caller wants a GPU image: get the image
   of the frame and replace it by what the shader makes of it. Returns 1 when that
   is done. Otherwise the caller gets the image as usual and does the work itself;
   *format is one it can ask for. */
static inline int placebo_compose_effect(mlt_frame frame,
                                         const char *glsl,
                                         int passes,
                                         const float *params,
                                         int param_count,
                                         uint8_t **image,
                                         mlt_image_format *format,
                                         int *width,
                                         int *height)
{
    const mlt_image_format requested = *format;
    const placebo_compose *gpu = placebo_compose_wanted(frame, requested);

    if (!gpu)
        return 0;
    if (!gpu->get_image(frame, image, format, width, height)
        && !gpu->shader(frame, glsl, passes, params, param_count, 0, 1, requested, image, format))
        return 1;
    *format = mlt_image_rgba;
    return 0;
}

/* GLSL to_yuv() and to_rgb() for effects that are defined on Y'CbCr. P15 is not 0
   for BT.601. Luma is 0 to 1 and chroma -0.5 to 0.5. */
#define PLACEBO_COMPOSE_YUV \
    "vec2 k() { return P15 != 0.0 ? vec2(0.299, 0.114) : vec2(0.2126, 0.0722); }\n" \
    "vec3 to_yuv(vec3 c) {\n" \
    "    float y = dot(c, vec3(k().x, 1.0 - k().x - k().y, k().y));\n" \
    "    return vec3(y, (c.b - y) / (2.0 - 2.0 * k().y), (c.r - y) / (2.0 - 2.0 * k().x));\n" \
    "}\n" \
    "vec3 to_rgb(vec3 c) {\n" \
    "    float r = c.x + (2.0 - 2.0 * k().x) * c.z;\n" \
    "    float b = c.x + (2.0 - 2.0 * k().y) * c.y;\n" \
    "    return clamp(vec3(r, (c.x - k().x * r - k().y * b) / (1.0 - k().x - k().y), b),\n" \
    "                 0.0, 1.0);\n" \
    "}\n"

/* Whether the CPU version of the frame's image would be BT.601 */
static inline int placebo_compose_is_601(mlt_frame frame)
{
    const int colorspace = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "colorspace");
    return colorspace == 601 || colorspace == 170 || colorspace == 470;
}

#endif /* PLACEBO_COMPOSE_API_H */
