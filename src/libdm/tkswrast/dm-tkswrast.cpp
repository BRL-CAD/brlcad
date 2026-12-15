/*                 D M - T K S W R A S T . C P P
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
/** @file dm-tkswrast.cpp
 *
 * Native Tk + osmesa implementation of libdm 3D display logic
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "tcl.h"
#include "tk.h"
#include <X11/Xutil.h>

#ifdef TKSWRAST_XSHM
#  include <sys/ipc.h>
#  include <sys/shm.h>
#  include <X11/extensions/XShm.h>
#endif

#include "OSMesa/gl.h"

extern "C" {
#include "dm.h"
#include "../dm-gl.h"
#include "../include/private.h"
}

#define TKSWRAST_CHANNEL_BITS 8
#define TKSWRAST_CHANNEL_MAX 0xFFUL
#define TKSWRAST_PIXEL_BITS 32
#define TKSWRAST_RGB_CHANNELS 3
#define TKSWRAST_OSMESA_PIXEL_SIZE 4	/* OSMESA_RGBA */

struct tkswrast_vars {
    Tk_Window top;
    Tk_Window xtkwin;
    GC gc;
    /* Server-side copy of the last frame, so Expose only needs a copy */
    Pixmap frame;
    int frame_w;
    int frame_h;
    int mapped_once;
    int (*orig_configureWin)(struct dm *, int);
    int (*orig_close)(struct dm *);
    /* Frame staging buffer, top row first, packed for the window visual */
    uint32_t *img_b;
    size_t img_b_size;
#ifdef TKSWRAST_XSHM
    /* MIT-SHM staging image, used instead of img_b when the server allows */
    int shm_usable;
    XImage *shm_img;
    XShmSegmentInfo shm;
    int shm_busy;	/* server may still be reading the segment */
#endif
    int channel_shift[TKSWRAST_RGB_CHANNELS];	/* R, G, B */
};

static int tkswrast_debug(void);
static void tkswrast_log(const char *fmt, ...);

static int
tkswrast_debug(void)
{
    const char *d = getenv("TKSWRAST_DEBUG");
    return (d && BU_STR_EQUAL(d, "1"));
}

static void
tkswrast_log(const char *fmt, ...)
{
    static FILE *lfp = NULL;
    if (!tkswrast_debug())
	return;

    if (!lfp) {
	const char *lfile = getenv("TKSWRAST_LOG_FILE");
	if (!lfile || !strlen(lfile))
	    lfile = "swrast_log.txt";
	lfp = fopen(lfile, "a");
	if (!lfp)
	    return;
    }

    va_list ap;
    va_start(ap, fmt);
    vfprintf(lfp, fmt, ap);
    va_end(ap);
    fflush(lfp);
}

static int
tkswrast_create_toplevel(Tcl_Interp *interp, const char *path, const char *screen)
{
    Tcl_Obj *command = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(command);
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj("toplevel", -1));
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj(path, -1));
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj("-screen", -1));
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj(screen, -1));
    int result = Tcl_EvalObjEx(interp, command, TCL_EVAL_DIRECT);
    Tcl_DecrRefCount(command);
    return result;
}

static void
tkswrast_destroy_path(Tcl_Interp *interp, const char *path)
{
    Tcl_Obj *command = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(command);
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj("destroy", -1));
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj(path, -1));
    (void)Tcl_EvalObjEx(interp, command, TCL_EVAL_DIRECT);
    Tcl_DecrRefCount(command);
}

static unsigned long
tkswrast_black_pixel(Tk_Window tkwin)
{
#ifdef TKSWRAST_X11
    return BlackPixelOfScreen(Tk_Screen(tkwin));
#else
    (void)tkwin;
    return 0;
#endif
}

static void
tkswrast_log_tk_hierarchy(struct dm *dmp)
{
    if (!tkswrast_debug() || !dmp || !dmp->i || !dmp->i->dm_interp)
	return;

    Tcl_Interp *ti = (Tcl_Interp *)dmp->i->dm_interp;
    struct bu_vls cmd = BU_VLS_INIT_ZERO;
    struct bu_vls out = BU_VLS_INIT_ZERO;

    bu_vls_printf(&cmd,
	    "set _w %s; set _p [winfo parent $_w]; set _mgr [winfo manager $_w]; "
	    "set _g [winfo geometry $_w]; set _pg [winfo geometry $_p]; "
	    "set _wch [winfo children $_w]; set _pch [winfo children $_p]; "
	    "list $_w $_p $_mgr $_g $_pg $_wch $_pch",
	    bu_vls_addr(&dmp->i->dm_pathName));
    if (Tcl_Eval(ti, bu_vls_addr(&cmd)) == TCL_OK) {
	bu_vls_printf(&out, "%s", Tcl_GetStringResult(ti));
	tkswrast_log("tkswrast_tk[%s]: %s\n", bu_vls_addr(&dmp->i->dm_pathName), bu_vls_addr(&out));
    } else {
	tkswrast_log("tkswrast_tk[%s]: hierarchy query failed: %s\n",
		bu_vls_addr(&dmp->i->dm_pathName), Tcl_GetStringResult(ti));
    }

    bu_vls_free(&out);
    bu_vls_free(&cmd);
}

static void
tkswrast_log_startup_windows(struct dm *dmp, const char *tag)
{
    if (!tkswrast_debug() || !dmp || !dmp->i || !dmp->i->dm_interp)
	return;

    Tcl_Interp *ti = (Tcl_Interp *)dmp->i->dm_interp;
    struct bu_vls cmd = BU_VLS_INIT_ZERO;

    bu_vls_printf(&cmd,
	    "set _r {}; "
	    "foreach _w {.id_0 .topid_0} {"
	    "if {[winfo exists $_w]} {"
	    "lappend _r $_w [winfo ismapped $_w] [winfo geometry $_w] [winfo manager $_w] [winfo children $_w]"
	    "} else {"
	    "lappend _r $_w missing"
	    "}"
	    "}; "
	    "set _cw %s; "
	    "if {[winfo exists $_cw]} {lappend _r $_cw [winfo ismapped $_cw] [winfo geometry $_cw] [winfo manager $_cw]} ; "
	    "set _pw [winfo parent $_cw]; "
	    "if {[winfo exists $_pw]} {lappend _r $_pw [winfo ismapped $_pw] [winfo geometry $_pw] [winfo manager $_pw]} ; "
	    "set _r",
	    bu_vls_addr(&dmp->i->dm_pathName));

    if (Tcl_Eval(ti, bu_vls_addr(&cmd)) == TCL_OK) {
	tkswrast_log("tkswrast_startup[%s][%s]: %s\n",
		bu_vls_addr(&dmp->i->dm_pathName),
		tag ? tag : "",
		Tcl_GetStringResult(ti));
    } else {
	tkswrast_log("tkswrast_startup[%s][%s]: query failed: %s\n",
		bu_vls_addr(&dmp->i->dm_pathName),
		tag ? tag : "",
		Tcl_GetStringResult(ti));
    }

    bu_vls_free(&cmd);
}

/* Shift of an 8-bit channel mask, or -1 if the visual packs channels
 * some other way. */
static int
tkswrast_channel_shift(unsigned long mask)
{
    for (int shift = 0; shift + TKSWRAST_CHANNEL_BITS <= TKSWRAST_PIXEL_BITS; shift += TKSWRAST_CHANNEL_BITS) {
	if (mask == (TKSWRAST_CHANNEL_MAX << shift))
	    return shift;
    }
    return -1;
}

static void
tkswrast_present(struct tkswrast_vars *tv)
{
    if (!tv->frame || !Tk_IsMapped(tv->xtkwin))
	return;
    Display *dpy = Tk_Display(tv->xtkwin);
    XCopyArea(dpy, tv->frame, Tk_WindowId(tv->xtkwin), tv->gc, 0, 0, tv->frame_w, tv->frame_h, 0, 0);
    XFlush(dpy);
}

static int
tkswrast_host_byte_order(void)
{
    return (bu_byteorder() == BU_BIG_ENDIAN) ? MSBFirst : LSBFirst;
}

#ifdef TKSWRAST_XSHM
static int
tkswrast_shm_error(ClientData clientData, XErrorEvent *UNUSED(errEventPtr))
{
    *(int *)clientData = 1;
    return 0;
}

static void
tkswrast_shm_release(struct tkswrast_vars *tv)
{
    if (!tv->shm_img)
	return;
    Display *dpy = Tk_Display(tv->xtkwin);
    XShmDetach(dpy, &tv->shm);
    XSync(dpy, False);
    shmdt(tv->shm.shmaddr);
    tv->shm_img->data = NULL;
    XDestroyImage(tv->shm_img);
    tv->shm_img = NULL;
    tv->shm_busy = 0;
}

/* Shared memory image for a width x height frame, or NULL if MIT-SHM is
 * unavailable (e.g. a remote display), in which case it stays off. */
static XImage *
tkswrast_shm_image(struct tkswrast_vars *tv, int width, int height)
{
    if (tv->shm_img && tv->shm_img->width == width && tv->shm_img->height == height)
	return tv->shm_img;
    tkswrast_shm_release(tv);
    if (!tv->shm_usable)
	return NULL;

    Display *dpy = Tk_Display(tv->xtkwin);
    XImage *img = XShmCreateImage(dpy, Tk_Visual(tv->xtkwin), Tk_Depth(tv->xtkwin),
	    ZPixmap, NULL, &tv->shm, width, height);
    if (!img || img->bits_per_pixel != TKSWRAST_PIXEL_BITS ||
	    img->byte_order != tkswrast_host_byte_order()) {
	if (img)
	    XDestroyImage(img);
	tv->shm_usable = 0;
	return NULL;
    }

    tv->shm.shmid = shmget(IPC_PRIVATE, (size_t)img->bytes_per_line * (size_t)height, IPC_CREAT | 0600);
    void *addr = (tv->shm.shmid < 0) ? (void *)-1 : shmat(tv->shm.shmid, NULL, 0);
    int failed = (addr == (void *)-1);
    if (!failed) {
	tv->shm.shmaddr = img->data = (char *)addr;
	tv->shm.readOnly = True;
	Tk_ErrorHandler handler = Tk_CreateErrorHandler(dpy, -1, -1, -1, tkswrast_shm_error, (ClientData)&failed);
	XShmAttach(dpy, &tv->shm);
	XSync(dpy, False);
	Tk_DeleteErrorHandler(handler);
	if (failed)
	    shmdt(addr);
    }
    /* Removed once both sides detach; nothing leaks if we crash. */
    if (tv->shm.shmid >= 0)
	shmctl(tv->shm.shmid, IPC_RMID, NULL);

    if (failed) {
	img->data = NULL;
	XDestroyImage(img);
	tv->shm_usable = 0;
	return NULL;
    }
    tv->shm_img = img;
    return img;
}
#endif

/* Buffer for the next frame's pixels, packed for the window visual. */
static uint32_t *
tkswrast_stage(struct tkswrast_vars *tv, int width, int height)
{
#ifdef TKSWRAST_XSHM
    XImage *shm_img = tkswrast_shm_image(tv, width, height);
    if (shm_img) {
	/* The server must finish reading the last frame first. */
	if (tv->shm_busy)
	    XSync(Tk_Display(tv->xtkwin), False);
	tv->shm_busy = 0;
	return (uint32_t *)shm_img->data;
    }
#endif
    size_t need = (size_t)width * (size_t)height * sizeof(uint32_t);
    if (!tv->img_b || tv->img_b_size < need) {
	tv->img_b = (uint32_t *)bu_realloc(tv->img_b, need, "tkswrast image buffer");
	tv->img_b_size = need;
    }
    return tv->img_b;
}

/* Upload the staged frame to the frame pixmap and show it.  The image
 * goes to a pixmap rather than straight to the window because Xlib
 * splits a large XPutImage into several requests, and a rootless server
 * (XQuartz) pushes the window to the compositor between each of them.
 * Tk emulates these calls on Aqua and Windows, so this one path serves
 * all three platforms. */
static void
tkswrast_upload(struct tkswrast_vars *tv, int width, int height)
{
    Display *dpy = Tk_Display(tv->xtkwin);
    if (!tv->frame || tv->frame_w != width || tv->frame_h != height) {
	if (tv->frame)
	    Tk_FreePixmap(dpy, tv->frame);
	tv->frame = Tk_GetPixmap(dpy, Tk_WindowId(tv->xtkwin), width, height, Tk_Depth(tv->xtkwin));
	tv->frame_w = width;
	tv->frame_h = height;
    }

#ifdef TKSWRAST_XSHM
    if (tv->shm_img) {
	XShmPutImage(dpy, tv->frame, tv->gc, tv->shm_img, 0, 0, 0, 0, width, height, False);
	tv->shm_busy = 1;
	tkswrast_present(tv);
	return;
    }
#endif

    XImage *img = XCreateImage(dpy, Tk_Visual(tv->xtkwin), Tk_Depth(tv->xtkwin),
	    ZPixmap, 0, (char *)tv->img_b, width, height, TKSWRAST_PIXEL_BITS, 0);
    if (!img)
	return;

    /* img_b holds host-order 32-bit pixels; Xlib swaps if the server differs. */
    img->byte_order = tkswrast_host_byte_order();
    XPutImage(dpy, tv->frame, tv->gc, img, 0, 0, 0, 0, width, height);

    /* The pixels belong to img_b, so detach them before freeing the image. */
    img->data = NULL;
    XDestroyImage(img);

    tkswrast_present(tv);
}

/* Aqua draws to a window only inside the view's drawRect, so on Aqua the
 * copy from tkswrast_upload lands here via Expose; X11 needs this for
 * real exposes. */
static void
tkswrast_expose(ClientData clientData, XEvent *eventPtr)
{
    if (eventPtr->xexpose.count == 0)
	tkswrast_present((struct tkswrast_vars *)clientData);
}

static int
tkswrast_configureWin(struct dm *dmp, int force)
{
    struct tkswrast_vars *tv = (struct tkswrast_vars *)dmp->i->dm_udata;
    struct bview *view = (struct bview *)dm_get_ctx(dmp);
    if (!tv || !view)
	return BRLCAD_ERROR;

    int width = Tk_Width(tv->xtkwin);
    int height = Tk_Height(tv->xtkwin);
    if ((width <= 1 || height <= 1) && tv->top) {
	int pw = Tk_Width(tv->top);
	int ph = Tk_Height(tv->top);
	if (pw > 1 && ph > 1) {
	    width = pw;
	    height = ph;
	}
    }
    if (tkswrast_debug()) {
	tkswrast_log("tkswrast_configureWin[%s]: force=%d tk=%dx%d dm(before)=%dx%d top=%d\n",
		bu_vls_addr(&dmp->i->dm_pathName), force, width, height,
		dmp->i->dm_width, dmp->i->dm_height, dmp->i->dm_top);
	tkswrast_log_tk_hierarchy(dmp);
	tkswrast_log_startup_windows(dmp, "configure");
    }
    if (width < 2 || height < 2)
	return BRLCAD_OK;

    if (!force && dmp->i->dm_width == width && dmp->i->dm_height == height)
	return BRLCAD_OK;

    Tk_GeometryRequest(tv->xtkwin, width, height);
    if (!Tk_IsMapped(tv->xtkwin) && width > 1 && height > 1)
	Tk_MapWindow(tv->xtkwin);

    view->gv_width = width;
    view->gv_height = height;

    int result = tv->orig_configureWin(dmp, 1);
    if (result != BRLCAD_OK)
	return result;

    if (!tv->mapped_once && width > 1 && height > 1) {
	tv->mapped_once = 1;
	dm_set_dirty(dmp, 1);
    }

    if (tkswrast_debug()) {
	tkswrast_log("tkswrast_configureWin[%s]: dm(after)=%dx%d aspect=%g\n",
		bu_vls_addr(&dmp->i->dm_pathName), dmp->i->dm_width, dmp->i->dm_height, dmp->i->dm_aspect);
    }

    return BRLCAD_OK;
}

static int
tkswrast_SwapBuffers(struct dm *dmp)
{
    struct tkswrast_vars *tv = (struct tkswrast_vars *)dmp->i->dm_udata;
    if (!tv)
	return BRLCAD_OK;

    int ww = Tk_Width(tv->xtkwin);
    int wh = Tk_Height(tv->xtkwin);
    if (ww > 0 && wh > 0 && (ww != dmp->i->dm_width || wh != dmp->i->dm_height)) {
	(void)dmp->i->dm_configureWin(dmp, 1);
    }

    const int src_w = dm_get_width(dmp);
    const int src_h = dm_get_height(dmp);

    int width = src_w;
    int height = src_h;
    int dw = Tk_Width(tv->xtkwin);
    int dh = Tk_Height(tv->xtkwin);
    if (dw < 2 || dh < 2) {
	if (tkswrast_debug()) {
	    tkswrast_log("tkswrast_swap[%s]: defer tiny tk=%dx%d osmesa=%dx%d\n",
		    bu_vls_addr(&dmp->i->dm_pathName), dw, dh, src_w, src_h);
	}
	return BRLCAD_OK;
    }
    if (dw > 0 && dh > 0) {
	if (dw < width)
	    width = dw;
	if (dh < height)
	    height = dh;
    }

    if (tkswrast_debug()) {
	tkswrast_log("tkswrast_swap[%s]: tk=%dx%d osmesa=%dx%d blit=%dx%d dm=%dx%d\n",
		bu_vls_addr(&dmp->i->dm_pathName), ww, wh, src_w, src_h, width, height,
		dmp->i->dm_width, dmp->i->dm_height);
    }

    uint32_t *dst = tkswrast_stage(tv, width, height);

    unsigned char *src = NULL;
    if (dm_get_display_image(dmp, &src, 0, 1) != BRLCAD_OK || !src)
	return BRLCAD_ERROR;

    /* OSMesa rows are bottom-up RGBA; X images are top-down. */
    for (int y = 0; y < height; y++) {
	const unsigned char *sp = src + (size_t)(src_h - 1 - y) * (size_t)src_w * TKSWRAST_OSMESA_PIXEL_SIZE;
	uint32_t *dp = dst + (size_t)y * (size_t)width;
	for (int x = 0; x < width; x++, sp += TKSWRAST_OSMESA_PIXEL_SIZE) {
	    dp[x] = ((uint32_t)sp[0] << tv->channel_shift[0]) |
		((uint32_t)sp[1] << tv->channel_shift[1]) |
		((uint32_t)sp[2] << tv->channel_shift[2]);
	}
    }

    tkswrast_upload(tv, width, height);
    bu_free(src, "tkswrast captured image");
    return BRLCAD_OK;
}

static int
tkswrast_doevent(struct dm *dmp, void *UNUSED(vclientData), void *veventPtr)
{
    /* Expose is repainted from the saved frame by tkswrast_expose.
     * Re-rendering here would loop on Aqua, where every blit comes
     * back as an Expose. */
    XEvent *eventPtr = (XEvent *)veventPtr;
    if (eventPtr && eventPtr->type != Expose) {
	dm_set_dirty(dmp, 1);
    }
    return TCL_OK;
}

static int
tkswrast_close(struct dm *dmp)
{
    struct tkswrast_vars *tv = (struct tkswrast_vars *)dmp->i->dm_udata;
    int (*orig_close)(struct dm *) = NULL;
    if (tv) {
	orig_close = tv->orig_close;
	if (tv->xtkwin) {
	    Tk_DeleteEventHandler(tv->xtkwin, ExposureMask, tkswrast_expose, (ClientData)tv);
#ifdef TKSWRAST_XSHM
	    tkswrast_shm_release(tv);
#endif
	    if (tv->frame)
		Tk_FreePixmap(Tk_Display(tv->xtkwin), tv->frame);
	    if (tv->gc)
		Tk_FreeGC(Tk_Display(tv->xtkwin), tv->gc);
	    Tk_DestroyWindow(tv->xtkwin);
	}
	if (tv->img_b)
	    bu_free(tv->img_b, "tkswrast image buffer");
	bu_free(tv, "tkswrast vars");
	dmp->i->dm_udata = NULL;
    }
    if (orig_close)
	return orig_close(dmp);
    return BRLCAD_OK;
}

static int
tkswrast_viable(const char *UNUSED(dpy_string))
{
    return 1;
}

static struct dm *
tkswrast_open(void *ctx, void *vinterp, int argc, const char **argv)
{
    Tcl_Interp *interp = (Tcl_Interp *)vinterp;
    Tk_Window tkwin = Tk_MainWindow(interp);
    if (!tkwin)
	return DM_NULL;

    struct dm *dmp = dm_open(ctx, interp, "swrast", argc, argv);
    if (!dmp)
	return DM_NULL;

    dmp->i->dm_interp = (void *)interp;

    struct tkswrast_vars *tv = NULL;
    BU_ALLOC(tv, struct tkswrast_vars);
    tv->orig_configureWin = dmp->i->dm_configureWin;
    tv->orig_close = dmp->i->dm_close;

    /* The wrapped offscreen backend deliberately has no default display.
     * For this Tk presentation layer, use the display Tk actually opened.
     * This remains correct for X11, Win32, and Aqua even when the process
     * inherited an unrelated DISPLAY value.  An explicit -d remains intact
     * and is validated below by Tk_CreateWindowFromPath. */
    if (bu_vls_strlen(&dmp->i->dm_dName) == 0) {
	bu_vls_printf(&dmp->i->dm_dName, "%s.%d", Tk_DisplayName(tkwin),
		Tk_ScreenNumber(tkwin));
    }

    char *cp = strrchr(bu_vls_addr(&dmp->i->dm_pathName), '.');
    if (dmp->i->dm_top) {
	if (tkswrast_create_toplevel(interp, bu_vls_addr(&dmp->i->dm_pathName),
		bu_vls_addr(&dmp->i->dm_dName)) != TCL_OK) {
	    bu_free(tv, "tkswrast vars");
	    dm_close(dmp);
	    return DM_NULL;
	}
	tv->xtkwin = Tk_NameToWindow(interp,
		bu_vls_addr(&dmp->i->dm_pathName), tkwin);
	tv->top = tv->xtkwin;
    } else {
	if (!cp || cp == bu_vls_addr(&dmp->i->dm_pathName)) {
	    tv->top = tkwin;
	    cp = (char *)bu_vls_addr(&dmp->i->dm_pathName);
	    if (*cp == '.')
		cp++;
	} else {
	    struct bu_vls top_vls = BU_VLS_INIT_ZERO;
	    bu_vls_strncpy(&top_vls, bu_vls_addr(&dmp->i->dm_pathName), cp - bu_vls_addr(&dmp->i->dm_pathName));
	    tv->top = Tk_NameToWindow(interp, bu_vls_addr(&top_vls), tkwin);
	    bu_vls_free(&top_vls);
	    cp++;
	}
	if (tv->top)
	    tv->xtkwin = Tk_CreateWindow(interp, tv->top, cp, (char *)NULL);
	else
	    tv->xtkwin = NULL;
    }

    if (tkswrast_debug()) {
	tkswrast_log("tkswrast_open: path=%s top=%d\n", bu_vls_addr(&dmp->i->dm_pathName), dmp->i->dm_top);
    }

    tkswrast_log_startup_windows(dmp, "open-precreate");

    if (!tv->xtkwin) {
	if (dmp->i->dm_top)
	    tkswrast_destroy_path(interp, bu_vls_addr(&dmp->i->dm_pathName));
	bu_free(tv, "tkswrast vars");
	dm_close(dmp);
	return DM_NULL;
    }

    if (dmp->i->dm_top) {
	Tk_GeometryRequest(tv->xtkwin, dmp->i->dm_width, dmp->i->dm_height);
    } else {
	int pw = Tk_Width(tv->top);
	int ph = Tk_Height(tv->top);
	if (tkswrast_debug()) {
	    tkswrast_log("tkswrast_open: embedded parent initial size=%dx%d\n", pw, ph);
	}
	if (pw > 1 && ph > 1) {
	    struct bview *view = (struct bview *)dm_get_ctx(dmp);
	    dmp->i->dm_width = pw;
	    dmp->i->dm_height = ph;
	    Tk_GeometryRequest(tv->xtkwin, pw, ph);
	    if (view) {
		view->gv_width = pw;
		view->gv_height = ph;
	    }
	}
    }
    Tk_SetWindowBackground(tv->xtkwin, tkswrast_black_pixel(tv->xtkwin));
    Tk_MakeWindowExist(tv->xtkwin);

    {
	Visual *vis = Tk_Visual(tv->xtkwin);
	const unsigned long masks[TKSWRAST_RGB_CHANNELS] = {vis->red_mask, vis->green_mask, vis->blue_mask};
	for (int c = 0; c < TKSWRAST_RGB_CHANNELS; c++) {
	    tv->channel_shift[c] = tkswrast_channel_shift(masks[c]);
	    if (tv->channel_shift[c] < 0) {
		bu_log("tkswrast: unsupported visual (masks %lx %lx %lx), need 8 bits per channel\n",
			masks[0], masks[1], masks[2]);
		Tk_DestroyWindow(tv->xtkwin);
		bu_free(tv, "tkswrast vars");
		dm_close(dmp);
		return DM_NULL;
	    }
	}
    }
    {
	/* Frame copies come from our own pixmap, never an obscured source. */
	XGCValues gcv;
	gcv.graphics_exposures = False;
	tv->gc = Tk_GetGC(tv->xtkwin, GCGraphicsExposures, &gcv);
    }
#ifdef TKSWRAST_XSHM
    tv->shm_usable = XShmQueryExtension(Tk_Display(tv->xtkwin));
#endif
    Tk_CreateEventHandler(tv->xtkwin, ExposureMask, tkswrast_expose, (ClientData)tv);

    dmp->i->dm_udata = (void *)tv;
    dmp->i->dm_id = Tk_WindowId(tv->xtkwin);
    bu_vls_sprintf(&dmp->i->dm_tkName, "%s", Tk_Name(tv->xtkwin));

    dmp->i->dm_close = tkswrast_close;
    dmp->i->dm_viable = tkswrast_viable;
    dmp->i->dm_configureWin = tkswrast_configureWin;
    dmp->i->dm_SwapBuffers = tkswrast_SwapBuffers;
    dmp->i->dm_doevent = tkswrast_doevent;
    dmp->i->dm_graphical = 1;
    dmp->i->graphics_system = "Tk";
    dmp->i->dm_name = "tkswrast";
    dmp->i->dm_lname = "Tk OSMesa swrast graphics";

    dm_set_zbuffer(dmp, 1);
    {
	struct gl_vars *mvars = (struct gl_vars *)dmp->i->m_vars;
	if (mvars) {
	    /* The wrapped swrast enables fast wireframe by default; keep
	     * the full OpenGL path here unless it is requested. */
	    mvars->fast_wireframe = 0;
	    mvars->fast_wireframe_active = 0;
	    mvars->adaptive_zclip = 1;
	    mvars->adaptive_zclip_factor = 2.0;
	    mvars->adaptive_zclip_min = 100.0;
	    mvars->adaptive_zclip_max = 5000.0;
	}
    }

    if (dmp->i->dm_top)
	Tk_MapWindow(tv->xtkwin);
    if (tkswrast_debug()) {
	tkswrast_log("tkswrast_open: child mapped size=%dx%d parent size=%dx%d\n",
		Tk_Width(tv->xtkwin), Tk_Height(tv->xtkwin),
		Tk_Width(tv->top), Tk_Height(tv->top));
	tkswrast_log_tk_hierarchy(dmp);
	tkswrast_log_startup_windows(dmp, "open-postmap");
    }
    (void)dmp->i->dm_configureWin(dmp, 1);

    /* Ensure each embedded Tk DM gets configure callbacks, matching the
     * expected Tk-driven resize behavior used by other windowed DMs. */
    {
	Tcl_Interp *ti = (Tcl_Interp *)dmp->i->dm_interp;
	if (ti) {
	    struct bu_vls tcmd = BU_VLS_INIT_ZERO;
	    bu_vls_printf(&tcmd, "bind %s <Configure> {catch {%%W configure}}", bu_vls_addr(&dmp->i->dm_pathName));
	    (void)Tcl_Eval(ti, bu_vls_addr(&tcmd));
	    bu_vls_trunc(&tcmd, 0);
	    bu_vls_printf(&tcmd, "event generate %s <Configure>", bu_vls_addr(&dmp->i->dm_pathName));
	    (void)Tcl_Eval(ti, bu_vls_addr(&tcmd));
	    bu_vls_free(&tcmd);
	}
    }

    dm_set_dirty(dmp, 1);

    return dmp;
}

static struct dm_impl dm_tkswrast_impl = []() {
    struct dm_impl impl = {};
    impl.dm_open = tkswrast_open;
    impl.dm_close = tkswrast_close;
    impl.dm_viable = tkswrast_viable;
    impl.dm_configureWin = tkswrast_configureWin;
    impl.dm_SwapBuffers = tkswrast_SwapBuffers;
    impl.dm_doevent = tkswrast_doevent;
    impl.dm_graphical = 1;
    impl.graphics_system = "Tk";
    impl.dm_name = "tkswrast";
    impl.dm_lname = "Tk OSMesa swrast graphics";
    return impl;
}();

__BEGIN_DECLS
struct dm dm_tkswrast = { DM_MAGIC, &dm_tkswrast_impl, 0 };
__END_DECLS

#ifdef DM_PLUGIN
extern "C" COMPILER_DLLEXPORT const struct dm_plugin *
dm_plugin_info(void)
{
    static const struct dm_plugin info = { DM_API, &dm_tkswrast };
    return &info;
}
#endif

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8 cino=N-s
