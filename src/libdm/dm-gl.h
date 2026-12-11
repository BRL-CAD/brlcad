/*                          D M - G L . H
 * BRL-CAD
 *
 * Copyright (c) 1993-2026 United States Government as represented by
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
/** @addtogroup libstruct dm */
/** @{ */
/** @file dm-gl.h
 *
 */

#ifndef DM_GL_H
#define DM_GL_H

#include "common.h"

#include "bio.h"

#include "vmath.h"
#include "bu.h"
#include "bv/vlist.h"
#include "bv/defines.h"
#include "dm.h"
#include "dm/extgl.h"

#define GL_SILENCE_DEPRECATION 1

#ifdef OSMESA
#  include "OSMesa/gl.h"
#else
#  if defined(HAVE_GL_GL_H)
#    include <GL/gl.h>
#  elif defined(HAVE_OPENGL_GL_H)
#    include <OpenGL/gl.h>
#  endif
#endif

#ifdef DMGL_LOCAL_IMPLEMENTATION
#  define DMGL_EXPORT
#else
#  define DMGL_EXPORT DM_EXPORT
#endif

/* The software provider can share an archive with native GL.  Hidden
 * visibility alone does not isolate symbols during static linking. */
#ifdef OSMESA
#  define dm_extgl dm_osmesa_dm_extgl
#  define dm_extgl_impl dm_osmesa_dm_extgl_impl
#  define dm_gl_borrow_fb dm_osmesa_dm_gl_borrow_fb
#  define dm_gl_configure dm_osmesa_dm_gl_configure
#  define dm_gl_create dm_osmesa_dm_gl_create
#  define dm_gl_data dm_osmesa_dm_gl_data
#  define dm_gl_context_clear dm_osmesa_dm_gl_context_clear
#  define dm_gl_initialize dm_osmesa_dm_gl_initialize
#  define dm_gl_open dm_osmesa_dm_gl_open
#  define dm_gl_own_fb dm_osmesa_dm_gl_own_fb
#  define dm_gl_viable dm_osmesa_dm_gl_viable
#  define drawLine2D dm_osmesa_drawLine2D
#  define drawLine3D dm_osmesa_drawLine3D
#  define drawLines3D dm_osmesa_drawLines3D
#  define gl_beginDList dm_osmesa_gl_beginDList
#  define gl_bind_texture dm_osmesa_gl_bind_texture
#  define gl_bound_flag_hook dm_osmesa_gl_bound_flag_hook
#  define gl_bound_hook dm_osmesa_gl_bound_hook
#  define gl_capture_buffer dm_osmesa_gl_capture_buffer
#  define gl_colorchange dm_osmesa_gl_colorchange
#  define gl_debug dm_osmesa_gl_debug
#  define gl_debug_hook dm_osmesa_gl_debug_hook
#  define gl_dlist_cache_clear dm_osmesa_gl_dlist_cache_clear
#  define gl_debug_print dm_osmesa_gl_debug_print
#  define gl_draw dm_osmesa_gl_draw
#  define gl_drawBegin dm_osmesa_gl_drawBegin
#  define gl_drawDList dm_osmesa_gl_drawDList
#  define gl_drawEnd dm_osmesa_gl_drawEnd
#  define gl_drawLine2D dm_osmesa_gl_drawLine2D
#  define gl_drawLine3D dm_osmesa_gl_drawLine3D
#  define gl_drawLines3D dm_osmesa_gl_drawLines3D
#  define gl_drawPoint2D dm_osmesa_gl_drawPoint2D
#  define gl_drawPoint3D dm_osmesa_gl_drawPoint3D
#  define gl_drawPoints3D dm_osmesa_gl_drawPoints3D
#  define gl_drawVList dm_osmesa_gl_drawVList
#  define gl_drawVList_gl dm_osmesa_gl_drawVList_gl
#  define gl_drawVListHiddenLine dm_osmesa_gl_drawVListHiddenLine
#  define gl_draw_data_axes dm_osmesa_gl_draw_data_axes
#  define gl_draw_display_list dm_osmesa_gl_draw_display_list
#  define gl_draw_obj dm_osmesa_gl_draw_obj
#  define gl_endDList dm_osmesa_gl_endDList
#  define gl_fogHint dm_osmesa_gl_fogHint
#  define gl_fog_hook dm_osmesa_gl_fog_hook
#  define gl_fast_drawVList dm_osmesa_gl_fast_drawVList
#  define gl_freeDLists dm_osmesa_gl_freeDLists
#  define gl_genDLists dm_osmesa_gl_genDLists
#  define gl_getBound dm_osmesa_gl_getBound
#  define gl_getBoundFlag dm_osmesa_gl_getBoundFlag
#  define gl_getDisplayImage dm_osmesa_gl_getDisplayImage
#  define gl_write_image dm_osmesa_gl_write_image
#  define gl_getLight dm_osmesa_gl_getLight
#  define gl_getTransparency dm_osmesa_gl_getTransparency
#  define gl_getZBuffer dm_osmesa_gl_getZBuffer
#  define gl_getZClip dm_osmesa_gl_getZClip
#  define gl_get_internal dm_osmesa_gl_get_internal
#  define gl_gradient_bg dm_osmesa_gl_gradient_bg
#  define gl_hud_begin dm_osmesa_gl_hud_begin
#  define gl_hud_end dm_osmesa_gl_hud_end
#  define gl_lighting_hook dm_osmesa_gl_lighting_hook
#  define gl_loadMatrix dm_osmesa_gl_loadMatrix
#  define gl_loadPMatrix dm_osmesa_gl_loadPMatrix
#  define gl_logfile dm_osmesa_gl_logfile
#  define gl_logfile_hook dm_osmesa_gl_logfile_hook
#  define gl_osmesa_dm dm_osmesa_gl_osmesa_dm
#  define gl_popPMatrix dm_osmesa_gl_popPMatrix
#  define gl_printglmat dm_osmesa_gl_printglmat
#  define gl_printmat dm_osmesa_gl_printmat
#  define gl_put_internal dm_osmesa_gl_put_internal
#  define gl_reshape dm_osmesa_gl_reshape
#  define gl_setBGColor dm_osmesa_gl_setBGColor
#  define gl_setBound dm_osmesa_gl_setBound
#  define gl_setBoundFlag dm_osmesa_gl_setBoundFlag
#  define gl_setDepthMask dm_osmesa_gl_setDepthMask
#  define gl_setFGColor dm_osmesa_gl_setFGColor
#  define gl_setLight dm_osmesa_gl_setLight
#  define gl_setLineAttr dm_osmesa_gl_setLineAttr
#  define gl_setTransparency dm_osmesa_gl_setTransparency
#  define gl_setWinBounds dm_osmesa_gl_setWinBounds
#  define gl_setZBuffer dm_osmesa_gl_setZBuffer
#  define gl_setZClip dm_osmesa_gl_setZClip
#  define gl_text_raster_pos dm_osmesa_gl_text_raster_pos
#  define gl_texture_cache_clear dm_osmesa_gl_texture_cache_clear
#  define gl_texture_cache_end_frame dm_osmesa_gl_texture_cache_end_frame
#  define gl_transparency_hook dm_osmesa_gl_transparency_hook
#  define gl_vparse dm_osmesa_gl_vparse
#  define gl_zbuffer_hook dm_osmesa_gl_zbuffer_hook
#  define gl_zclip_hook dm_osmesa_gl_zclip_hook
#  define glvars_init dm_osmesa_glvars_init
#endif

#define CMAP_BASE 40

/* Map +/-2048 GED space into -1.0..+1.0 :: x/2048*/
#define GED2IRIS(x)	(((float)(x))*0.00048828125)

#define DM_REVERSE_COLOR_BYTE_ORDER(_shift, _mask) {    \
        _shift = 24 - _shift;                           \
        switch (_shift) {                               \
            case 0:                                     \
                _mask >>= 24;                           \
                break;                                  \
            case 8:                                     \
                _mask >>= 8;                            \
                break;                                  \
            case 16:                                    \
                _mask <<= 8;                            \
                break;                                  \
            case 24:                                    \
                _mask <<= 24;                           \
                break;                                  \
        }                                               \
    }

#define gl_MV_O(_m) offsetof(struct gl_vars, _m)

struct gl_internal_vars {
    int faceFlag;
    GLdouble faceplate_mat[16];
    GLclampf r1, g1, b1, r2, g2, b2;

    double xlim_view;  /* args for glOrtho*/
    double ylim_view;

    /* lighting parameters */
    float amb_three[4];
    float light0_position[4];
    float light0_diffuse[4];
    float wireColor[4];
    float ambientColor[4];
    float specularColor[4];
    float diffuseColor[4];
    float backDiffuseColorDark[4];
    float backDiffuseColorLight[4];
};

/* Line stipple patterns (factor 1).  Software paths that draw lines
 * without OpenGL use the same patterns so dashed lines match. */
#define DMGL_SOLID_LINE_STIPPLE 0xFFFF
#define DMGL_DASHED_LINE_STIPPLE 0xCF33
#define DMGL_STIPPLE_BITS_MASK 0xF

struct gl_vars {
    struct dm *this_dm;
    struct bu_hash_tbl *texture_cache;
    int cueing_on;
    int zclipping_on;
    int zbuffer_on;
    int lighting_on;
    int fast_wireframe;
    int fast_wireframe_active;
    mat_t loaded_mat;		/* last non-stereo gl_loadMatrix input */
    int loaded_mat_valid;
    int transparency_on;
    int fastfog;
    double fogdensity;
    int zbuf;
    int rgb;
    int doublebuffer;
    int depth;
    struct bu_vls log;
    double bound;
    int boundFlag;
    int adaptive_zclip;
    double adaptive_zclip_factor;
    double adaptive_zclip_min;
    double adaptive_zclip_max;
    struct gl_internal_vars i;
};

__BEGIN_DECLS
DMGL_EXPORT extern struct dm dm_extgl;


/* For debugging - print specified string, and additional state
 * information depending on dm_debugLevel settings (such as
 * GL_MODELVIEW and GL_PROJECTION matrices) */
/* Backend prototypes provide metadata and platform hooks; drawing and lifecycle
 * always come from extgl. The common layer owns callback data when release is supplied,
 * including on failure. Borrowed external contexts pass NULL for release. */
DMGL_EXPORT extern struct dm *dm_gl_open(const struct dm *backend,
    const struct dm_extgl_context *host, void (*release)(void *),
    int argc, const char **argv);

/* Native adapters can create platform resources after options are parsed,
 * then initialize GL. On failure, close the partially initialized manager. */
DMGL_EXPORT extern struct dm *dm_gl_create(const struct dm *backend,
    const struct dm_extgl_context *host, void (*release)(void *),
    int argc, const char **argv, struct bu_vls *init_proc);
DMGL_EXPORT extern int dm_gl_initialize(struct dm *dmp);
/* Invalidate resources before replacing a context.  A lost context must not
 * delete GL names in whichever unrelated context happens to be current. */
DMGL_EXPORT extern void dm_gl_context_clear(struct dm *dmp, int have_context);
DMGL_EXPORT extern void gl_dlist_cache_clear(struct dm *dmp, int have_context);
DMGL_EXPORT extern int dm_gl_configure(struct dm *dmp, int force);
DMGL_EXPORT extern int dm_gl_viable(const char *display);
DMGL_EXPORT extern void *dm_gl_data(struct dm *dmp);
DMGL_EXPORT extern void dm_gl_own_fb(struct dm *dmp);
DMGL_EXPORT extern int dm_gl_borrow_fb(struct dm *dmp, struct fb *fbp);

DMGL_EXPORT extern void gl_gradient_bg(struct gl_vars *vars);
DMGL_EXPORT extern void gl_texture_cache_end_frame(struct dm *dmp);
DMGL_EXPORT extern int gl_capture_buffer(struct dm *dmp, unsigned char **image,
    int flip, int alpha, GLenum buffer);
DMGL_EXPORT extern int gl_text_raster_pos(struct dm *dmp, fastf_t x,
    fastf_t y, int use_aspect);
DMGL_EXPORT extern void gl_debug_print(struct dm *dmp, const char *title, int lvl);

DMGL_EXPORT extern struct bu_structparse gl_vparse[];

DMGL_EXPORT extern void glvars_init(struct dm *dmp);

DMGL_EXPORT extern int drawLine2D(struct dm *dmp, fastf_t X1, fastf_t Y1, fastf_t X2, fastf_t Y2, const char *log_bu);
DMGL_EXPORT extern int drawLine3D(struct dm *dmp, point_t pt1, point_t pt2, const char *log_bu, float *wireColor);
DMGL_EXPORT extern int drawLines3D(struct dm *dmp, int npoints, point_t *points, int lflag, const char *log_bu, float *wireColor);

DMGL_EXPORT extern int gl_beginDList(struct dm *dmp, unsigned int list);
DMGL_EXPORT extern int gl_debug(struct dm *dmp, int vl);
DMGL_EXPORT extern int gl_draw(struct dm *dmp, struct bv_vlist *(*callback_function)(void *), void **data);
DMGL_EXPORT extern int gl_drawBegin(struct dm *dmp);
DMGL_EXPORT extern int gl_drawDList(unsigned int list);
DMGL_EXPORT extern int gl_drawEnd(struct dm *dmp);
DMGL_EXPORT extern int gl_drawLine2D(struct dm *dmp, fastf_t X1, fastf_t Y1, fastf_t X2, fastf_t Y2);
DMGL_EXPORT extern int gl_drawLine3D(struct dm *dmp, point_t pt1, point_t pt2);
DMGL_EXPORT extern int gl_drawLines3D(struct dm *dmp, int npoints, point_t *points, int sflag);
DMGL_EXPORT extern int gl_drawPoint2D(struct dm *dmp, fastf_t x, fastf_t y);
DMGL_EXPORT extern int gl_drawPoint3D(struct dm *dmp, point_t point);
DMGL_EXPORT extern int gl_drawPoints3D(struct dm *dmp, int npoints, point_t *points);
DMGL_EXPORT extern int gl_drawVList(struct dm *dmp, struct bv_vlist *vp);
DMGL_EXPORT extern int gl_drawVListHiddenLine(struct dm *dmp, struct bv_vlist *vp);
DMGL_EXPORT extern int gl_draw_obj(struct dm *dmp, struct bv_scene_obj *s);
extern int gl_osmesa_dm(struct dm *dmp);
extern int gl_fast_drawVList(struct dm *dmp, struct bv_vlist *vp);
extern int gl_drawVList_gl(struct dm *dmp, struct bv_vlist *vp);
DMGL_EXPORT extern int gl_bind_texture(struct dm *dmp, const struct bv_texture *image);
DMGL_EXPORT extern void gl_texture_cache_clear(struct dm *dmp, int have_context);
DMGL_EXPORT extern int gl_draw_data_axes(struct dm *dmp, fastf_t sf,  struct bv_data_axes_state *bndasp);
DMGL_EXPORT extern int gl_draw_display_list(struct dm *dmp, struct display_list *obj);
DMGL_EXPORT extern int gl_endDList(struct dm *dmp);
DMGL_EXPORT extern int gl_freeDLists(struct dm *dmp, unsigned int list, int range);
DMGL_EXPORT extern int gl_genDLists(struct dm *dmp, size_t range);
DMGL_EXPORT extern int gl_getDisplayImage(struct dm *dmp, unsigned char **image, int flip, int alpha);
DMGL_EXPORT extern int gl_write_image(struct bu_vls *messages, FILE *file, struct dm *dmp);
DMGL_EXPORT extern int gl_get_internal(struct dm *dmp);
DMGL_EXPORT extern int gl_loadMatrix(struct dm *dmp, fastf_t *mat, int which_eye);
DMGL_EXPORT extern int gl_loadPMatrix(struct dm *dmp, const fastf_t *mat);
DMGL_EXPORT extern void gl_popPMatrix(struct dm *dmp);
DMGL_EXPORT extern int gl_logfile(struct dm *dmp, const char *filename);
DMGL_EXPORT extern int gl_hud_begin(struct dm *dmp);
DMGL_EXPORT extern int gl_hud_end(struct dm *dmp);
DMGL_EXPORT extern int gl_put_internal(struct dm *dmp);
DMGL_EXPORT extern int gl_reshape(struct dm *dmp, int width, int height);
DMGL_EXPORT extern int gl_setBGColor(struct dm *dmp, unsigned char r1, unsigned char g1, unsigned char b1, unsigned char r2, unsigned char g2, unsigned char b2);
DMGL_EXPORT extern int gl_setDepthMask(struct dm *dmp, int depthMask_on);
DMGL_EXPORT extern int gl_setFGColor(struct dm *dmp, unsigned char r, unsigned char g, unsigned char b, int strict, fastf_t transparency);
DMGL_EXPORT extern int gl_setLight(struct dm *dmp, int lighting_on);
DMGL_EXPORT extern int gl_getLight(struct dm *dmp);
DMGL_EXPORT extern int gl_setLineAttr(struct dm *dmp, int width, int style);
DMGL_EXPORT extern int gl_setTransparency(struct dm *dmp, int transparency_on);
DMGL_EXPORT extern int gl_getTransparency(struct dm *dmp);
DMGL_EXPORT extern int gl_setWinBounds(struct dm *dmp, fastf_t *w);
DMGL_EXPORT extern int gl_setZBuffer(struct dm *dmp, int zbuffer_on);
DMGL_EXPORT extern int gl_getZBuffer(struct dm *dmp);
DMGL_EXPORT extern int gl_setZClip(struct dm *dmp, int zclip);
DMGL_EXPORT extern int gl_getZClip(struct dm *dmp);
DMGL_EXPORT extern int gl_setBound(struct dm *dmp, double bound);
DMGL_EXPORT extern double gl_getBound(struct dm *dmp);
DMGL_EXPORT extern int gl_setBoundFlag(struct dm *dmp, int boundf);
DMGL_EXPORT extern int gl_getBoundFlag(struct dm *dmp);

DMGL_EXPORT extern void gl_bound_flag_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_bound_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_colorchange(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_debug_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_fogHint(struct dm *dmp, int fastfog);
DMGL_EXPORT extern void gl_fog_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_lighting_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_logfile_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_printglmat(struct bu_vls *tmp_vls, GLfloat *m);
DMGL_EXPORT extern void gl_printmat(struct bu_vls *tmp_vls, fastf_t *mat);
DMGL_EXPORT extern void gl_transparency_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_zbuffer_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
DMGL_EXPORT extern void gl_zclip_hook(const struct bu_structparse *sdp, const char *name, void *base, const char *value, void *data);
__END_DECLS

#endif /* DM_GL_H */

/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
