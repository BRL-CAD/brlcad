/*                        G L _ T E X T . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#ifndef DM_GL_TEXT_H
#define DM_GL_TEXT_H

/* Include after the backend's GL and Fontstash headers so these helpers
 * use the same GL entry points as the backend, including OSMesa's. */

#include "bu/app.h"

#define DM_GL_FONT_ATLAS_SIZE 512

/* Create the Fontstash context and load the display font.  The backend's
 * GL context must be current, since the atlas is a texture in it. */
static inline int
dm_gl_font_create(FONScontext **fs, int *font)
{
    *fs = glfonsCreate(DM_GL_FONT_ATLAS_SIZE, DM_GL_FONT_ATLAS_SIZE, FONS_ZERO_TOPLEFT);
    if (!*fs)
	return BRLCAD_ERROR;
    *font = fonsAddFont(*fs, "sans",
	bu_dir(NULL, 0, BU_DIR_DATA, "fonts", "ProFont.ttf", NULL));
    if (*font != FONS_INVALID)
	return BRLCAD_OK;
    glfonsDelete(*fs);
    *fs = NULL;
    return BRLCAD_ERROR;
}


/* Without the GL context that owns the atlas texture, free only the CPU
 * side: deleting the texture would act on whatever context is current. */
static inline void
dm_gl_font_destroy(FONScontext **fs, bool have_context)
{
    if (!*fs)
	return;
    if (!have_context)
	((GLFONScontext *)(*fs)->params.userPtr)->tex = 0;
    glfonsDelete(*fs);
    *fs = NULL;
}


/* Convert the current raster position to a Fontstash origin, whose y axis
 * points down from the top of the framebuffer. */
static inline bool
dm_gl_raster_text_origin(struct dm *dmp, GLfloat origin[2])
{
    GLboolean valid;
    GLfloat raster[4];
    glGetBooleanv(GL_CURRENT_RASTER_POSITION_VALID, &valid);
    if (!valid)
	return false;
    glGetFloatv(GL_CURRENT_RASTER_POSITION, raster);
    origin[0] = raster[0];
    origin[1] = dm_get_pixel_height(dmp) - raster[1];
    return true;
}


static inline bool
dm_gl_text_position(struct dm *dmp, fastf_t x, fastf_t y, int use_aspect, GLfloat origin[2])
{
    glPushAttrib(GL_CURRENT_BIT);
    const bool valid = gl_text_raster_pos(dmp, x, y, use_aspect) &&
	dm_gl_raster_text_origin(dmp, origin);
    glPopAttrib();
    return valid;
}


static inline int
dm_gl_draw_text_at(struct dm *dmp, FONScontext *fs, int font, int font_size,
    const char *text, const GLfloat origin[2])
{
    /* The HUD already uses a projection stack entry. Save the matrices
     * directly so text drawing works even at the minimum stack depth. */
    GLdouble projection[16], modelview[16];
    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    glGetDoublev(GL_MODELVIEW_MATRIX, modelview);
    glPushAttrib(GL_TRANSFORM_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, dm_get_pixel_width(dmp), dm_get_pixel_height(dmp), 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    const unsigned char *fg = dm_get_fg(dmp);
    fonsSetFont(fs, font);
    fonsSetSize(fs, font_size);
    fonsSetColor(fs, glfonsRGBA(fg[0], fg[1], fg[2], 255));
    fonsDrawText(fs, origin[0], origin[1], text, NULL);

    glLoadMatrixd(modelview);
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixd(projection);
    glPopAttrib();
    return BRLCAD_OK;
}


static inline int
dm_gl_draw_text(struct dm *dmp, FONScontext *fs, int font, int font_size,
    const char *text, fastf_t x, fastf_t y, int use_aspect)
{
    GLfloat origin[2];
    if (font == FONS_INVALID || !dm_gl_text_position(dmp, x, y, use_aspect, origin))
	return BRLCAD_OK;
    return dm_gl_draw_text_at(dmp, fs, font, font_size, text, origin);
}


/* Draw at the raster position the caller has already set. */
static inline int
dm_gl_draw_raster_text(struct dm *dmp, FONScontext *fs, int font, int font_size,
    const char *text)
{
    GLfloat origin[2];
    if (!fs || font == FONS_INVALID || !dm_gl_raster_text_origin(dmp, origin))
	return BRLCAD_OK;
    return dm_gl_draw_text_at(dmp, fs, font, font_size, text, origin);
}


static inline int
dm_gl_text_size(FONScontext *fs, int font, int font_size, const char *text,
    double *width, double *height)
{
    if (width) *width = 0.0;
    if (height) *height = 0.0;
    if (!fs || font == FONS_INVALID || !text)
	return BRLCAD_ERROR;
    float bounds[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    fonsSetFont(fs, font);
    fonsSetSize(fs, font_size);
    fonsTextBounds(fs, 0, 0, text, NULL, bounds);
    if (width) *width = bounds[2] - bounds[0];
    if (height) *height = bounds[3] - bounds[1];
    return BRLCAD_OK;
}


static inline int
dm_gl_text_bounds(struct dm *dmp, FONScontext *fs, int font, int font_size,
	vect2d_t *bmin, vect2d_t *bmax, const char *text, fastf_t x, fastf_t y, int use_aspect)
{
    GLfloat origin[2];
    if (font == FONS_INVALID || !dm_gl_text_position(dmp, x, y, use_aspect, origin))
	return BRLCAD_ERROR;

    GLfloat bounds[4] = {0};
    fonsSetFont(fs, font);
    fonsSetSize(fs, font_size);
    fonsTextBounds(fs, origin[0], origin[1], text, NULL, bounds);
    if (bmin)
	V2SET(*bmin, bounds[0], bounds[1]);
    if (bmax)
	V2SET(*bmax, bounds[2], bounds[3]);
    return BRLCAD_OK;
}

#endif /* DM_GL_TEXT_H */

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
