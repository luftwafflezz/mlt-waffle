/*
 * frei0r_helper.h -- frei0r helper
 * Copyright (c) 2008 Marco Gittler <g.marco@freenet.de>
 * Copyright (C) 2009-2019 Meltytech, LLC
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
#include "../placebo/compose_api.h"
#include <framework/mlt.h>

int process_frei0r_item(mlt_service,
                        mlt_position position,
                        double time,
                        int length,
                        mlt_frame,
                        uint8_t **image,
                        int *width,
                        int *height);
/* The GPU interface when the caller wants a GPU image and there is a GPU version
   of this plugin: a shader in the gpu folder of this module's data, else NULL. */
const placebo_compose *frei0r_gpu(mlt_service service, mlt_frame frame, mlt_image_format format);
/* Run that version on the GPU image of the frame. Returns 0 on success; on
   failure the image is untouched. */
int process_frei0r_gpu(mlt_service service,
                       const placebo_compose *gpu,
                       mlt_frame frame,
                       mlt_position position,
                       int length,
                       mlt_image_format requested,
                       uint8_t **image,
                       mlt_image_format *format,
                       int width);
void destruct(mlt_properties prop);
extern const char *CAIROBLEND_MODE_PROPERTY;
