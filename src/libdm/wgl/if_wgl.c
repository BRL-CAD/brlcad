/*                       I F _ W G L . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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
/** @addtogroup libstruct fb */
/** @{ */
/** @file if_wgl.c
 *
 * Frame Buffer Library interface for Windows OpenGL.
 *
 * There are several different Frame Buffer modes supported.  Set your
 * environment FB_FILE to the appropriate type.  Note that some of the
 * /dev/sgi modes are not supported, and there are some new
 * modes. (see the modeflag definitions below).
 *
 * /dev/wgl[options]
 *
 */
/** @} */

#include "common.h"

#include <stdlib.h>
#include <ctype.h>
#include <errno.h>

/* winsock (bsocket.h) first, ordering matters */
#include "bsocket.h"
#include "bio.h"
#include <windowsx.h>

#include "./fb_wgl.h"
#undef RED

#include "tk.h"
#include "tkPlatDecls.h"
#include "bu/color.h"
#include "bu/str.h"
#include "bu/snooze.h"
#include "bu/parallel.h"
#include "bu/binding.h"
#include "bu/file.h"
#include "rt/geom.h"
#include "raytrace.h"
#include "dm.h"
#include "../include/private.h"

// Unity building may result in our not getting the bu definition due to the
// undef above - make sure we have it
#ifndef RED
#  define RED 0
#endif

/* Internal callbacks etc.*/
static void wgl_do_event(struct fb *ifp);
static void expose_callback(struct fb *ifp, int eventPtr);

/* Other Internal routines */
static void fb_clipper(struct fb *ifp);
static int wgl_getmem(struct fb *ifp, int width, int height);
static void backbuffer_to_screen(struct fb *ifp, int one_y);

static int wgl_nwindows = 0; 	/* number of open windows */

extern struct fb wgl_interface;

struct fb *saveifp;
int titleBarHeight = 0;
int borderWidth = 0;


/*
 * Per window state information, overflow area.
 */
struct wininfo {
    short mi_curs_on;
    short mi_cmap_flag;		/* enabled when there is a non-linear map in memory */
    int mi_shmid;
    int mi_memwidth;		/* width of scanline in if_mem */
    short mi_xoff;		/* X viewport offset, rel. window*/
    short mi_yoff;		/* Y viewport offset, rel. window*/
    int mi_doublebuffer;	/* 0=singlebuffer 1=doublebuffer */
};


/*
 * Per window state information particular to the OpenGL interface
 */
struct wglinfo {
    HGLRC glxc;
    Display *dispp;		/* pointer to X display connection */
    Window wind;		/* Window identifier */
    int firstTime;
    int alive;
    unsigned int pending_high_surrogate;
    long event_mask;		/* event types to be received */
    short front_flag;		/* front buffer being used (b-mode) */
    short copy_flag;		/* pan and zoom copied from backbuffer */
    short soft_cmap_flag;	/* use software colormapping */
    int cmap_size;		/* hardware colormap size */
    int win_width;		/* actual window width */
    int win_height;		/* actual window height */
    int vp_width;		/* actual viewport width */
    int vp_height;		/* actual viewport height */
    struct fb_clip clip;	/* current view clipping */
    Window cursor;
    Colormap xcmap;		/* xstyle color map */
    int use_ext_ctrl;		/* for controlling the Wgl graphics engine externally */
    HDC hdc;
    HWND hwnd;

};


#define WIN(ptr)	((struct wininfo *)((ptr)->i->u1.p))
#define WINL(ptr)	((ptr)->i->u1.p)		/* left hand side version */
#define WGL(ptr)	((struct wglinfo *)((ptr)->i->u6.p))
#define WGLL(ptr)	((ptr)->i->u6.p)		/* left hand side version */
#define if_cmap		u3.p			/* color map in shared memory */
#define CMR(x)		((struct fb_cmap *)((x)->i->if_cmap))->cmr
#define CMG(x)		((struct fb_cmap *)((x)->i->if_cmap))->cmg
#define CMB(x)		((struct fb_cmap *)((x)->i->if_cmap))->cmb
#define if_zoomflag	u4.l			/* zoom > 1 */
#define if_mode		u5.l			/* see MODE_* defines */

#define MARGIN 4 /* # pixels margin to screen edge */

void
wgl_fb_context(struct fb *fbp, HGLRC context)
{
    if (fbp && fbp->i->if_magic == FB_WGL_MAGIC && WGL(fbp))
	WGL(fbp)->glxc = context;
}


#define CLIP_XTRA 1

#define WIN_L (ifp->i->if_max_width - ifp->i->if_width - MARGIN)
#define WIN_T (ifp->i->if_max_height - ifp->i->if_height - MARGIN)

/*
 * The mode has several independent bits:
 * SHARED -vs- MALLOC'ed memory for the image
 * TRANSIENT -vs- LINGERING windows
 * Windowed -vs- Centered Full screen
 * Suppress dither -vs- dither
 * Double -vs- Single buffered
 * DrawPixels -vs- CopyPixels
 */
#define MODE_1MASK	(1<<0)
#define MODE_1SHARED	(0<<0)	/* Use Shared memory */
#define MODE_1MALLOC	(1<<0)	/* Use malloc memory */

#define MODE_2MASK	(1<<1)
#define MODE_2TRANSIENT	(0<<1)
#define MODE_2LINGERING (1<<1)	/* leave window up after closing*/

#define MODE_4MASK	(1<<3)
#define MODE_4NORMAL	(0<<3)	/* dither if it seems necessary */
#define MODE_4NODITH	(1<<3)	/* suppress any dithering */

#define MODE_7MASK	(1<<6)
#define MODE_7NORMAL	(0<<6)	/* install colormap in hardware if possible*/
#define MODE_7SWCMAP	(1<<6)	/* use software colormapping */

#define MODE_9MASK	(1<<8)
#define MODE_9NORMAL	(0<<8)	/* doublebuffer if possible */
#define MODE_9SINGLEBUF	(1<<8)	/* singlebuffer only */

#define MODE_11MASK	(1<<10)
#define MODE_11NORMAL	(0<<10)	/* always draw from mem. to window */
#define MODE_11COPY	(1<<10)	/* keep full image on back buffer */

#define MODE_12MASK	(1<<11)
#define MODE_12NORMAL	(0<<11)
#define MODE_12DELAY_WRITES_TILL_FLUSH	(1<<11)
/* and copy current view to front */
#define MODE_15MASK	(1<<14)
#define MODE_15NORMAL	(0<<14)
#define MODE_15MASK	(1<<14)

static struct modeflags {
    char c;
    long mask;
    long value;
    char *help;
} modeflags[] = {
    { 'p',	MODE_1MASK, MODE_1MALLOC,
      "Private memory - else shared" },
    { 'l',	MODE_2MASK, MODE_2LINGERING,
      "Lingering window" },
    { 't',	MODE_2MASK, MODE_2TRANSIENT,
      "Transient window" },
    { 'd',  MODE_4MASK, MODE_4NODITH,
      "Suppress dithering - else dither if not 24-bit buffer" },
    { 'c',	MODE_7MASK, MODE_7SWCMAP,
      "Perform software colormap - else use hardware colormap if possible" },
    { 's',	MODE_9MASK, MODE_9SINGLEBUF,
      "Single buffer - else double buffer if possible" },
    { 'b',	MODE_11MASK, MODE_11COPY,
      "Fast pan and zoom using backbuffer copy - else normal " },
    { 'D',	MODE_12MASK, MODE_12DELAY_WRITES_TILL_FLUSH,
      "Don't update screen until fb_flush() is called.  (Double buffer sim)" },
    { '\0', 0, 0, "" }
};


static int
wgl_getmem(struct fb *ifp, int width, int height)
{
    errno = 0;
    if (fb_store_allocate(ifp, width, height) < 0) {
	fb_log("wgl_getmem: frame buffer memory allocation failed\n");
	return -1;
    }
    WIN(ifp)->mi_memwidth = width;
    return 0;
}


/*
 * Note: unlike sgi_xmit_scanlines, this function updates an arbitrary
 * rectangle of the frame buffer
 */
static void
wgl_xmit_scanlines(struct fb *ifp, int ybase, int nlines, int xbase, int npix)
{
    int y;
    int n;
    int sw_cmap;	/* !0 => needs software color map */
    struct fb_clip *clp;

    /* Caller is expected to handle attaching context, etc. */

    clp = &(WGL(ifp)->clip);

    if (WGL(ifp)->soft_cmap_flag  && WIN(ifp)->mi_cmap_flag) {
	sw_cmap = 1;
    } else {
	sw_cmap = 0;
    }

    if (xbase > clp->xpixmax || ybase > clp->ypixmax)
	return;
    if (xbase < clp->xpixmin)
	xbase = clp->xpixmin;
    if (ybase < clp->ypixmin)
	ybase = clp->ypixmin;

    if ((xbase + npix -1) > clp->xpixmax)
	npix = clp->xpixmax - xbase + 1;
    if ((ybase + nlines - 1) > clp->ypixmax)
	nlines = clp->ypixmax - ybase + 1;

    if (!WGL(ifp)->use_ext_ctrl) {
	if (!WGL(ifp)->copy_flag) {
	    /*
	     * Blank out areas of the screen around the image, if
	     * exposed.  In COPY mode, this is done in
	     * backbuffer_to_screen().
	     */

	    /* Blank out area left of image */
	    glColor3b(0, 0, 0);
	    if (clp->xscrmin < 0) glRecti(
		clp->xscrmin - CLIP_XTRA,
		clp->yscrmin - CLIP_XTRA,
		CLIP_XTRA,
		clp->yscrmax + CLIP_XTRA);

	    /* Blank out area below image */
	    if (clp->yscrmin < 0) glRecti(
		clp->xscrmin - CLIP_XTRA,
		clp->yscrmin - CLIP_XTRA,
		clp->xscrmax + CLIP_XTRA,
		CLIP_XTRA);

	    /* Blank out area right of image */
	    if (clp->xscrmax >= ifp->i->if_width) glRecti(
		ifp->i->if_width - CLIP_XTRA,
		clp->yscrmin - CLIP_XTRA,
		clp->xscrmax + CLIP_XTRA,
		clp->yscrmax + CLIP_XTRA);

	    /* Blank out area above image */
	    if (clp->yscrmax >= ifp->i->if_height) glRecti(
		clp->xscrmin - CLIP_XTRA,
		ifp->i->if_height- CLIP_XTRA,
		clp->xscrmax + CLIP_XTRA,
		clp->yscrmax + CLIP_XTRA);

	} else if (WGL(ifp)->front_flag) {
	    /* in COPY mode, always draw full sized image into
	     * backbuffer.  backbuffer_to_screen() is used to update
	     * the front buffer
	     */
	    glDrawBuffer(GL_BACK);
	    WGL(ifp)->front_flag = 0;
	    glMatrixMode(GL_PROJECTION);
	    glPushMatrix();	/* store current view clipping matrix*/
	    glLoadIdentity();
	    glOrtho(-0.25, ((GLdouble) WGL(ifp)->vp_width)-0.25,
		    -0.25, ((GLdouble) WGL(ifp)->vp_height)-0.25,
		    -1.0, 1.0);
	    glPixelZoom(1.0, 1.0);
	}
    }

    if (sw_cmap) {
	/* Software colormap each line as it's transmitted */
	int x;
	struct fb_pixel *wglp;
	struct fb_pixel *scanline;

	y = ybase;

	if (FB_DEBUG)
	    printf("Doing sw colormap xmit\n");

	/* Perform software color mapping into temp scanline */
	scanline = (struct fb_pixel *)calloc(ifp->i->if_width, sizeof(struct fb_pixel));
	if (scanline == NULL) {
	    fb_log("wgl_getmem: scanline memory malloc failed\n");
	    return;
	}

	for (n=nlines; n>0; n--, y++) {
	    wglp = (struct fb_pixel *)&ifp->i->if_mem[(y*WIN(ifp)->mi_memwidth) * sizeof(struct fb_pixel)];
	    for (x=xbase+npix-1; x>=xbase; x--) {
		scanline[x].red   = CMR(ifp)[wglp[x].red];
		scanline[x].green = CMG(ifp)[wglp[x].green];
		scanline[x].blue  = CMB(ifp)[wglp[x].blue];
	    }

	    glPixelStorei(GL_UNPACK_SKIP_PIXELS, xbase);
	    glRasterPos2i(xbase, y);
	    glDrawPixels(npix, 1, GL_BGRA_EXT, GL_UNSIGNED_BYTE, (const GLvoid *)scanline);
	}

	(void)free((void *)scanline);

    } else {
	/* No need for software colormapping */

	glPixelStorei(GL_UNPACK_ROW_LENGTH, WIN(ifp)->mi_memwidth);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, xbase);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, ybase);

	glRasterPos2i(xbase, ybase);
	glDrawPixels(npix, nlines, GL_BGRA_EXT, GL_UNSIGNED_BYTE,
		     (const GLvoid *) ifp->i->if_mem);

	glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    }
}


static int
wgl_action_fb_print_pixel_rgb(const struct bu_binding_event *event, const void *UNUSED(registered_data), void *event_data)
{
    struct fb *ifp = (struct fb *)event_data;
    int x = event->x, y = event->y;
    struct fb_pixel *wglp;

    if (!ifp) return 0;


    if (x < 0 || y < 0 || x >= ifp->i->if_width || y >= ifp->i->if_height) {
        fb_log("No RGB (outside image viewport)\n");
        return 1;
    }

    wglp = (struct fb_pixel *)&ifp->i->if_mem[
        (y*WIN(ifp)->mi_memwidth)*
        sizeof(struct fb_pixel)];

    fb_log("At image (%d, %d), real RGB=(%3d %3d %3d)\n",
           x, y, (int)wglp[x].red, (int)wglp[x].green, (int)wglp[x].blue);
    return 1;
}

static int
wgl_action_fb_close_window(const struct bu_binding_event *UNUSED(event), const void *UNUSED(registered_data), void *event_data)
{
    struct fb *ifp = (struct fb *)event_data;
    if (ifp) {
        WGL(ifp)->alive = 0;
    }
    return 1;
}

static const struct bu_binding_action wgl_binding_actions[] = {
    {"fb_print_pixel_rgb", wgl_action_fb_print_pixel_rgb, NULL},
    {"fb_close_window", wgl_action_fb_close_window, NULL},
    {NULL, NULL, NULL}
};


static unsigned int
wgl_binding_modifiers(void)
{
    return ((GetKeyState(VK_SHIFT) < 0) ? BU_BINDING_MOD_SHIFT : 0) |
	((GetKeyState(VK_CONTROL) < 0) ? BU_BINDING_MOD_CONTROL : 0) |
	((GetKeyState(VK_MENU) < 0) ? BU_BINDING_MOD_ALT : 0) |
	((GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) ? BU_BINDING_MOD_META : 0);
}


static const char *
wgl_binding_key(WPARAM code, unsigned int modifiers, char key[BU_BINDING_KEY_CAPACITY])
{
    switch (code) {
	case VK_ESCAPE: return "Escape";
	case VK_RETURN: return "Enter";
	case VK_TAB: return "Tab";
	case VK_BACK: return "Backspace";
	case VK_DELETE: return "Delete";
	case VK_INSERT: return "Insert";
	case VK_LEFT: return "ArrowLeft";
	case VK_RIGHT: return "ArrowRight";
	case VK_UP: return "ArrowUp";
	case VK_DOWN: return "ArrowDown";
	case VK_HOME: return "Home";
	case VK_END: return "End";
	case VK_PRIOR: return "PageUp";
	case VK_NEXT: return "PageDown";
	default: break;
    }
    if (code >= VK_F1 && code <= VK_F24) {
	(void)snprintf(key, BU_BINDING_KEY_CAPACITY, "F%u", (unsigned int)(code - VK_F1 + 1));
	return key;
    }
    /* Ctrl-letter character messages contain control codes.  AltGr text
     * is left to WM_CHAR, where the keyboard layout has resolved it. */
    if ((modifiers & BU_BINDING_MOD_CONTROL) && !(modifiers & BU_BINDING_MOD_ALT) &&
	((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')))
	return bu_binding_key_utf8((unsigned int)code, key) ? key : NULL;
    return NULL;
}

static int
wgl_dispatch_binding_key(struct fb *ifp, const char *key)
{
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_KEY_PRESS;
    event.key = key;
    event.modifiers = wgl_binding_modifiers();
    return bu_binding_process_event(dm_binding_set(), "fb", &event, wgl_binding_actions, ifp);
}

static LRESULT WINAPI
MainWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    /* Interactive applications receive queued events.  Standalone windows
     * resolve normalized input through their own binding handlers. */
    int interactive = fb_get_interactive(saveifp);
    struct fb_event ev;
    int ex = GET_X_LPARAM(lParam);
    int ey = saveifp->i->if_height - GET_Y_LPARAM(lParam) - 1;

    switch (uMsg) {
	case WM_PAINT:
	    if (!WGL(saveifp)->use_ext_ctrl)
		expose_callback(saveifp, 0);
	    /* Validate the update region so WM_PAINT is not continuously
	     * regenerated (which would otherwise spin a PeekMessage drain loop
	     * forever and starve the application's event polling). */
	    ValidateRect(hWnd, NULL);
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_EXPOSE;
		fb_enqueue_event(saveifp, &ev);
	    }
	    break;
	case WM_LBUTTONDOWN:
	case WM_MBUTTONDOWN:
	case WM_RBUTTONDOWN:
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_BUTTON_PRESS;
		ev.button = (uMsg == WM_LBUTTONDOWN) ? 1 : (uMsg == WM_MBUTTONDOWN) ? 2 : 3;
		ev.x = ex;
		ev.y = ey;
		fb_enqueue_event(saveifp, &ev);
	    } else {
		struct bu_binding_event input = BU_BINDING_EVENT_INIT;
		input.type = BU_BINDING_MOUSE_PRESS;
		input.button = (uMsg == WM_LBUTTONDOWN) ? BU_BINDING_BUTTON_LEFT :
		    (uMsg == WM_MBUTTONDOWN) ? BU_BINDING_BUTTON_MIDDLE : BU_BINDING_BUTTON_RIGHT;
		input.x = ex;
		input.y = ey;
		input.modifiers = wgl_binding_modifiers();
		bu_binding_process_event(dm_binding_set(), "fb", &input, wgl_binding_actions, saveifp);
	    }
	    break;
	case WM_CLOSE:
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_CLOSE;
		fb_enqueue_event(saveifp, &ev);
	    } else {
		WGL(saveifp)->alive = 0;
	    }
	    break;
	case WM_LBUTTONUP:
	case WM_MBUTTONUP:
	case WM_RBUTTONUP:
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_BUTTON_RELEASE;
		ev.button = (uMsg == WM_LBUTTONUP) ? 1 : (uMsg == WM_MBUTTONUP) ? 2 : 3;
		ev.x = ex;
		ev.y = ey;
		fb_enqueue_event(saveifp, &ev);
	    }
	    break;
	case WM_MOUSEMOVE:
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_MOTION;
		ev.x = ex;
		ev.y = ey;
		fb_enqueue_event(saveifp, &ev);
	    } else {
		return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	    }
	    break;
	case WM_SYSKEYDOWN:
	case WM_KEYDOWN:
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_KEY_PRESS;
		/* VK codes for digits and letters coincide with ASCII */
		ev.keycode = (int)wParam;
		fb_enqueue_event(saveifp, &ev);
	    } else {
		char key[BU_BINDING_KEY_CAPACITY];
		const char *name = wgl_binding_key(wParam, wgl_binding_modifiers(), key);
		WGL(saveifp)->pending_high_surrogate = 0;
		if (!name || wgl_dispatch_binding_key(saveifp, name) <= 0)
		    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	    }
	    break;
	case WM_CHAR:
	case WM_SYSCHAR:
	    if (!interactive) {
		char key[BU_BINDING_KEY_CAPACITY];
		if (bu_binding_key_utf16(&WGL(saveifp)->pending_high_surrogate, (unsigned int)wParam, key) &&
		    wgl_dispatch_binding_key(saveifp, key) <= 0)
		    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
		return 0;
	    }
	    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	case WM_UNICHAR:
	    if (wParam == UNICODE_NOCHAR)
		return TRUE;
	    if (!interactive) {
		char key[BU_BINDING_KEY_CAPACITY];
		if (bu_binding_key_utf8((unsigned int)wParam, key))
		    (void)wgl_dispatch_binding_key(saveifp, key);
		return 0;
	    }
	    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	case WM_KILLFOCUS:
	    WGL(saveifp)->pending_high_surrogate = 0;
	    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	case WM_MOUSEWHEEL:
	    if (!interactive) {
		struct bu_binding_event input = BU_BINDING_EVENT_INIT;
		POINT point = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
		if (!ScreenToClient(hWnd, &point))
		    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
		input.type = BU_BINDING_MOUSE_WHEEL;
		input.x = point.x;
		input.y = saveifp->i->if_height - point.y - 1;
		input.wheel = (double)GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
		input.modifiers = wgl_binding_modifiers();
		if (bu_binding_process_event(dm_binding_set(), "fb", &input, wgl_binding_actions, saveifp) > 0)
		    return 0;
	    }
	    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	case WM_KEYUP:
	    break;
	case WM_SIZE:
	    if (interactive) {
		memset(&ev, 0, sizeof(ev));
		ev.type = FB_EVENT_RESIZE;
		ev.x = LOWORD(lParam);
		ev.y = HIWORD(lParam);
		fb_enqueue_event(saveifp, &ev);
	    }
	    return DefWindowProcW(hWnd, uMsg, wParam, lParam);
	default:
	    return DefWindowProcW (hWnd, uMsg, wParam, lParam);
    }

    return 1;
}

/*
 * Select an appropriate visual, and set flags.
 *
 * The user requires support for:
 * -OpenGL rendering in RGBA mode
 *
 * The user may desire support for:
 * -a single-buffered OpenGL context
 * -a double-buffered OpenGL context
 * -hardware colormapping (DirectColor)
 *
 * We first try to satisfy all requirements and desires. If that
 * fails, we remove the desires one at a time until we succeed or
 * until only requirements are left. If at any stage more than one
 * visual meets the current criteria, the visual with the greatest
 * depth is chosen.
 *
 * The following flags are set:
 * WIN(ifp)->mi_doublebuffer
 * WGL(ifp)->soft_cmap_flag
 *
 * Return 0 on failure.
 */
static int
wgl_choose_visual(struct fb *ifp)
{
	int iPixelFormat;
	PIXELFORMATDESCRIPTOR pfd;
	BOOL good;

	iPixelFormat = GetPixelFormat(WGL(ifp)->hdc);
	pfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
	pfd.nVersion = 1;
	pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER | PFD_TYPE_RGBA | PFD_STEREO;
	pfd.iPixelType = PFD_TYPE_RGBA;
	pfd.cColorBits = 24;
	pfd.cRedBits = 0;
	pfd.cRedShift = 0;
	pfd.cGreenBits = 0;
	pfd.cGreenShift = 0;
	pfd.cBlueBits = 0;
	pfd.cBlueShift = 0;
	pfd.cAlphaBits = 0;
	pfd.cAlphaShift = 0;
	pfd.cAccumBits = 0;
	pfd.cAccumRedBits = 0;
	pfd.cAccumGreenBits = 0;
	pfd.cAccumBlueBits = 0;
	pfd.cAccumAlphaBits = 0;
	pfd.cDepthBits = 32;
	pfd.cStencilBits = 0;
	pfd.cAuxBuffers = 0;
	pfd.iLayerType = PFD_MAIN_PLANE;
	pfd.bReserved = 0;
	pfd.dwLayerMask = 0;
	pfd.dwVisibleMask = 0;
	pfd.dwDamageMask = 0;

	iPixelFormat = ChoosePixelFormat(WGL(ifp)->hdc, &pfd);
	good = SetPixelFormat(WGL(ifp)->hdc, iPixelFormat, &pfd);

	WIN(ifp)->mi_doublebuffer = 1;
	WGL(ifp)->soft_cmap_flag = 1;

	if (good)
		return 1;
	return 0;
}


static int
wgl_open(struct fb *ifp, const char *file, int width, int height)
{
    enum { WINDOW_TITLE_CAPACITY = 128 };
    char title[WINDOW_TITLE_CAPACITY];
    WCHAR wide_title[WINDOW_TITLE_CAPACITY];
    int mode;
    WNDCLASSW wndclass;
    int gotvisual;

    FB_CK_FB(ifp->i);

    saveifp = ifp;

    /*
     * First, attempt to determine operating mode for this open, based
     * upon the "unit number" or flags.  file = "/dev/wgl###"
     */
    mode = MODE_2LINGERING | MODE_12DELAY_WRITES_TILL_FLUSH;

    if (file != NULL) {
	const char *cp;
	char modebuf[80];
	char *mp;
	int alpha;
	struct modeflags *mfp;

	if (bu_strncmp(file, ifp->i->if_name, strlen(ifp->i->if_name))) {
	    /* How did this happen? */
	    mode = 0;
	} else {
	    /* Parse the options */
	    alpha = 0;
	    mp = &modebuf[0];
	    cp = &file[8];
	    while (*cp != '\0' && !isspace(*cp)) {
		*mp++ = *cp;	/* copy it to buffer */
		if (isdigit(*cp)) {
		    cp++;
		    continue;
		}
		alpha++;
		for (mfp = modeflags; mfp->c != '\0'; mfp++) {
		    if (mfp->c == *cp) {
			mode = (mode&~mfp->mask)|mfp->value;
			break;
		    }
		}
		if (mfp->c == '\0' && *cp != '-') {
		    fb_log("if_wgl: unknown option '%c' ignored\n", *cp);
		}
		cp++;
	    }
	    *mp = '\0';
	    if (!alpha)
		mode |= atoi(modebuf);
	}
    }
    ifp->i->if_mode = mode;

    /*
     * Allocate extension memory sections, addressed by
     * WIN(ifp)->mi_xxx and WGL(ifp)->xxx
     */

    if ((WINL(ifp) = (char *)calloc(1, sizeof(struct wininfo))) == NULL) {
	fb_log("wgl_open:  wininfo malloc failed\n");
	return -1;
    }
    if ((WGLL(ifp) = (char *)calloc(1, sizeof(struct wglinfo))) == NULL) {
	fb_log("wgl_open:  wglinfo malloc failed\n");
	return -1;
    }

    WIN(ifp)->mi_shmid = -1;	/* indicate no shared memory */

    /* use defaults if invalid width and height specified */
    if (width <= 0)
	width = ifp->i->if_width;
    if (height <= 0)
	height = ifp->i->if_height;
    /* use max values if width and height are greater */
    if (width > ifp->i->if_max_width)
	width = ifp->i->if_max_width;
    if (height > ifp->i->if_max_height)
	height = ifp->i->if_max_height;

    ifp->i->if_width = width;
    ifp->i->if_height = height;

    WIN(ifp)->mi_curs_on = 1;

    /* Build a descriptive window title bar */
    (void)snprintf(title, sizeof(title), "BRL-CAD /dev/wgl %s, %s",
		   ((ifp->i->if_mode & MODE_2MASK) == MODE_2TRANSIENT) ?
		   "Transient Win":
		   "Lingering Win",
		   ((ifp->i->if_mode & MODE_1MASK) == MODE_1MALLOC) ?
		   "Private Mem" :
		   "Shared Mem");

    /* initialize window state variables before calling wgl_getmem */
    ifp->i->if_zoomflag = 0;
    ifp->i->if_xzoom = 1;	/* for zoom fakeout */
    ifp->i->if_yzoom = 1;	/* for zoom fakeout */
    ifp->i->if_xcenter = width/2;
    ifp->i->if_ycenter = height/2;

    /* Allocate memory, potentially with a screen repaint */
    if (wgl_getmem(ifp, width, height) < 0)
	return -1;

    /* Register the frame class */
    wndclass.style         = 0;
    wndclass.lpfnWndProc   = MainWndProc;
    wndclass.cbClsExtra    = 0;
    wndclass.cbWndExtra    = 0;
    wndclass.hInstance     = Tk_GetHINSTANCE();
    wndclass.hIcon         = LoadIconW(Tk_GetHINSTANCE(), L"Win OpenGL");
    wndclass.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wndclass.hbrBackground = (HBRUSH)(COLOR_WINDOW+1);
    wndclass.lpszMenuName  = L"Win OpenGL";
    wndclass.lpszClassName = L"Win OpenGL";

    if (!RegisterClassW(&wndclass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
	fb_log("wgl_open: cannot register window class (%lu)\n", (unsigned long)GetLastError());
	return -1;
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, title, -1, wide_title, WINDOW_TITLE_CAPACITY)) {
	fb_log("wgl_open: cannot convert window title\n");
	return -1;
    }

    titleBarHeight = GetSystemMetrics(SM_CYCAPTION);
    borderWidth = GetSystemMetrics(SM_CYFRAME);

    WGL(ifp)->hwnd = CreateWindowW(
	L"Win OpenGL",  /* pointer to registered class name */
	wide_title, /* pointer to window name */
	WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, /* window style */
	CW_USEDEFAULT, /* horizontal position of window */
	CW_USEDEFAULT, /* vertical position of window */
	ifp->i->if_width + 2 * borderWidth, /* window width */
	ifp->i->if_height + titleBarHeight + 2 * borderWidth, /* window height */
	NULL, /* handle to parent or owner window */
	NULL, /* handle to menu or child-window identifier */
	Tk_GetHINSTANCE(), /* handle to application instance */
	NULL /* pointer to window-creation data */
	);

    if (!WGL(ifp)->hwnd) {
	fb_log("wgl_open: cannot create window (%lu)\n", (unsigned long)GetLastError());
	return -1;
    }
    WGL(ifp)->hdc = GetDC(WGL(ifp)->hwnd);


    /* Choose an appropriate visual. */
    gotvisual = wgl_choose_visual(ifp);
    if (!gotvisual) {
	fb_log("wgl_open: Couldn't find an appropriate visual.  Exiting.\n");
	return -1;
    }

    WGL(ifp)->glxc = wglCreateContext(WGL(ifp)->hdc);

    /* count windows */
    wgl_nwindows++;

    WGL(ifp)->alive = 1;
    WGL(ifp)->firstTime = 1;

    ShowWindow(WGL(ifp)->hwnd, SW_SHOW);
    UpdateWindow(WGL(ifp)->hwnd);

    /* Loop through events until first exposure event is processed */
    while (WGL(ifp)->firstTime == 1)
	wgl_do_event(ifp);

    return 0;
}


static struct fb_platform_specific *
wgl_get_fbps(uint32_t magic)
{
    struct fb_platform_specific *fb_ps = NULL;
    struct wgl_fb_info *data = NULL;
    BU_GET(fb_ps, struct fb_platform_specific);
    BU_GET(data, struct wgl_fb_info);
    fb_ps->magic = magic;
    fb_ps->data = data;
    return fb_ps;
}


static void
wgl_put_fbps(struct fb_platform_specific *fbps)
{
    BU_CKMAG(fbps, FB_WGL_MAGIC, "wgl framebuffer");
    BU_PUT(fbps->data, struct wgl_fb_info);
    BU_PUT(fbps, struct fb_platform_specific);
    return;
}


static int
open_existing(struct fb *ifp,
	      Display *dpy,
	      Window win,
	      Colormap cmap,
	      HDC hdc,
	      int width,
	      int height,
	      HGLRC glxc,
	      int double_buffer,
	      int soft_cmap)
{

    /* XXX for now use private memory */
    ifp->i->if_mode = MODE_1MALLOC;

    /*
     * Allocate extension memory sections, addressed by
     * WIN(ifp)->mi_xxx and WGL(ifp)->xxx
     */

    if ((WINL(ifp) = (char *)calloc(1, sizeof(struct wininfo))) == NULL) {
	fb_log("wgl_open:  wininfo malloc failed\n");
	return -1;
    }
    if ((WGLL(ifp) = (char *)calloc(1, sizeof(struct wglinfo))) == NULL) {
	fb_log("wgl_open:  wglinfo malloc failed\n");
	return -1;
    }

    WGL(ifp)->use_ext_ctrl = 1;

    WIN(ifp)->mi_shmid = -1;	/* indicate no shared memory */
    ifp->i->if_width = ifp->i->if_max_width = width;
    ifp->i->if_height = ifp->i->if_max_height = height;

    WGL(ifp)->win_width = WGL(ifp)->vp_width = width;
    WGL(ifp)->win_height = WGL(ifp)->vp_height = height;

    WIN(ifp)->mi_curs_on = 1;

    /* initialize window state variables before calling wgl_getmem */
    ifp->i->if_zoomflag = 0;
    ifp->i->if_xzoom = 1;	/* for zoom fakeout */
    ifp->i->if_yzoom = 1;	/* for zoom fakeout */
    ifp->i->if_xcenter = width/2;
    ifp->i->if_ycenter = height/2;

    /* Allocate memory, potentially with a screen repaint */
    if (wgl_getmem(ifp, width, height) < 0)
	return -1;

    WGL(ifp)->dispp = dpy;

    WGL(ifp)->glxc = glxc;
    WIN(ifp)->mi_cmap_flag = !fb_store_colormap_is_linear(ifp);
    WGL(ifp)->soft_cmap_flag = soft_cmap;
    WIN(ifp)->mi_doublebuffer = double_buffer;
    WGL(ifp)->xcmap = cmap;

    WGL(ifp)->wind = win;
    WGL(ifp)->hdc = hdc;
    ++wgl_nwindows;

    WGL(ifp)->alive = 1;
    WGL(ifp)->firstTime = 1;

    fb_clipper(ifp);

    return 0;
}


int
wgl_open_existing(struct fb *ifp, int width, int height, struct fb_platform_specific *fb_p)
{
    struct wgl_fb_info *wgl_internal = (struct wgl_fb_info *)fb_p->data;
    BU_CKMAG(fb_p, FB_WGL_MAGIC, "wgl framebuffer");
    return open_existing(ifp, wgl_internal->dpy, wgl_internal->win, wgl_internal->cmap,
			 wgl_internal->hdc, width, height,
			 wgl_internal->glxc, wgl_internal->double_buffer, wgl_internal->soft_cmap);
    return 0;
}


static int
wgl_final_close(struct fb *ifp)
{
    if (FB_DEBUG)
	printf("wgl_final_close: All done...goodbye!\n");

    if (WGL(ifp)->glxc) {
	wglDeleteContext(WGL(ifp)->glxc);
    }
    if (WGL(ifp)->hdc) {
	ReleaseDC(WGL(ifp)->hwnd, WGL(ifp)->hdc);
    }
    DestroyWindow(WGL(ifp)->hwnd);

    if (WINL(ifp) != NULL) {
	/* free up memory associated with image */

	/* free private memory */
	(void)free(ifp->i->if_mem);
	/* free state information */
	(void)free((char *)WINL(ifp));
	WINL(ifp) = NULL;
    }

    if (WGLL(ifp) != NULL) {
	(void) free((char *)WGLL(ifp));
	WGLL(ifp) = NULL;
    }

    wgl_nwindows--;
    return 0;
}


static int
wgl_flush(struct fb *ifp)
{
    if ((ifp->i->if_mode & MODE_12MASK) == MODE_12DELAY_WRITES_TILL_FLUSH) {

	if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
	    fb_log("Warning, wgl_flush: wglMakeCurrent unsuccessful.\n");
	}

	/* Send entire in-memory buffer to the screen, all at once */
	wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
	if (WIN(ifp)->mi_doublebuffer) {
	    SwapBuffers(WGL(ifp)->hdc);
	} else {
	    if (WGL(ifp)->copy_flag) {
		backbuffer_to_screen(ifp, -1);
	    }
	}

	/* unattach context for other threads to use, also flushes */
	wglMakeCurrent(NULL, NULL);
    }
    glFlush();
    return 0;
}


/*
 * Handle any pending input events
 */
static int
wgl_poll(struct fb *ifp)
{
    wgl_do_event(ifp);

    if (WGL(ifp)->alive)
	return 0;
    return 1;
}


static int
wgl_close(struct fb *ifp)
{

    wgl_flush(ifp);

    /* only the last open window can linger -
     * call final_close if not lingering
     */
    if (wgl_nwindows > 1 ||
	(ifp->i->if_mode & MODE_2MASK) == MODE_2TRANSIENT)
	return wgl_final_close(ifp);

    if (FB_DEBUG)
	printf("wgl_close: remaining open to linger awhile.\n");

    /*
     * else:
     *
     * LINGER mode.  Don't return to caller until user mouses "close"
     * menu item.  This may delay final processing in the calling
     * function for some time, but the assumption is that the user
     * wishes to compare this image with others.
     *
     * Since we plan to linger here, long after our invoker expected
     * us to be gone, be certain that no file descriptors remain open
     * to associate us with pipelines, network connections, etc., that
     * were ALREADY ESTABLISHED before the point that fb_open() was
     * called.
     *
     * The simple for i=0..20 loop will not work, because that smashes
     * some window-manager files.  Therefore, we content ourselves
     * with eliminating stdin.
     */
    fclose(stdin);

    while (!wgl_poll(ifp)) {
	bu_snooze(fb_poll_rate(ifp));
    }

    return 0;
}


int
wgl_close_existing(struct fb *ifp)
{
    /*
      if (WGL(ifp)->cursor)
      XDestroyWindow(WGL(ifp)->dispp, WGL(ifp)->cursor);
    */

    if (WINL(ifp) != NULL) {
	/* free up memory associated with image */
	/* free private memory */
	(void)free(ifp->i->if_mem);
	/* free state information */
	(void)free((char *)WINL(ifp));
	WINL(ifp) = NULL;
    }

    if (WGLL(ifp) != NULL) {
	(void) free((char *)WGLL(ifp));
	WGLL(ifp) = NULL;
    }

    return 0;
}


/*
 * Free memory resources, and close.
 */
static int
wgl_free(struct fb *ifp)
{
    int ret;

    if (FB_DEBUG)
	printf("entering wgl_free\n");

    /* Close the framebuffer */
    ret = wgl_final_close(ifp);

    return ret;
}


/**
 * pp is a pointer to beginning of memory segment
 */
static int
wgl_clear(struct fb *ifp, unsigned char *pp)
{
    if (FB_DEBUG)
	printf("entering wgl_clear\n");

    fb_store_clear(ifp, WIN(ifp)->mi_memwidth, pp);

    if (WGL(ifp)->use_ext_ctrl) {
	return 0;
    }

    if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
	fb_log("Warning, wgl_clear: wglMakeCurrent unsuccessful.\n");
    }

    if (pp != RGBPIXEL_NULL) {
	glClearColor(pp[RED]/255.0, pp[GRN]/255.0, pp[BLU]/255.0, 0.0);
    } else {
	glClearColor(0, 0, 0, 0);
    }

    if (WGL(ifp)->copy_flag) {
	/* COPY mode: clear both buffers */
	if (WGL(ifp)->front_flag) {
	    glDrawBuffer(GL_BACK);
	    glClear(GL_COLOR_BUFFER_BIT);
	    glDrawBuffer(GL_FRONT);
	    glClear(GL_COLOR_BUFFER_BIT);
	} else {
	    glDrawBuffer(GL_FRONT);
	    glClear(GL_COLOR_BUFFER_BIT);
	    glDrawBuffer(GL_BACK);
	    glClear(GL_COLOR_BUFFER_BIT);
	}
    } else {
	glClear(GL_COLOR_BUFFER_BIT);
	if (WIN(ifp)->mi_doublebuffer) {
	    SwapBuffers(WGL(ifp)->hdc);
	}
    }

    /* unattach context for other threads to use */
    wglMakeCurrent(NULL, NULL);

    return 0;
}


static int
wgl_view(struct fb *ifp, int xcenter, int ycenter, int xzoom, int yzoom)
{
    struct fb_clip *clp;
    int changed;

    if (FB_DEBUG)
	printf("entering wgl_view\n");

    changed = fb_store_view(ifp, xcenter, ycenter, xzoom, yzoom);
    if (changed <= 0)
	return changed;

    if (ifp->i->if_xzoom > 1 || ifp->i->if_yzoom > 1)
	ifp->i->if_zoomflag = 1;
    else ifp->i->if_zoomflag = 0;


    if (WGL(ifp)->use_ext_ctrl) {
	fb_clipper(ifp);
    } else {
	if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
	    fb_log("Warning, wgl_view: wglMakeCurrent unsuccessful.\n");
	}

	/* Set clipping matrix and zoom level */
	glMatrixMode(GL_PROJECTION);
	if (WGL(ifp)->copy_flag && !WGL(ifp)->front_flag) {
	    /* COPY mode - no changes to backbuffer copy - just
	     * need to update front buffer
	     */
	    glPopMatrix();
	    glDrawBuffer(GL_FRONT);
	    WGL(ifp)->front_flag = 1;
	}
	glLoadIdentity();

	fb_clipper(ifp);
	clp = &(WGL(ifp)->clip);
	glOrtho(clp->oleft, clp->oright, clp->obottom, clp->otop, -1.0, 1.0);
	glPixelZoom((float) ifp->i->if_xzoom, (float) ifp->i->if_yzoom);

	if (WGL(ifp)->copy_flag) {
	    backbuffer_to_screen(ifp, -1);
	} else {
	    wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
	    if (WIN(ifp)->mi_doublebuffer) {
		SwapBuffers(WGL(ifp)->hdc);
	    }
	}

	/* unattach context for other threads to use */
	wglMakeCurrent(NULL, NULL);
    }

    return 0;
}


static int
wgl_getview(struct fb *ifp, int *xcenter, int *ycenter, int *xzoom, int *yzoom)
{
    if (FB_DEBUG)
	printf("entering wgl_getview\n");

    return fb_sim_getview(ifp, xcenter, ycenter, xzoom, yzoom);
}


/*
 * read count pixels into pixelp starting at x, y
 */
static ssize_t
wgl_read(struct fb *ifp, int x, int y, unsigned char *pixelp, size_t count)
{
    if (FB_DEBUG)
	printf("entering wgl_read\n");

    return fb_store_read(ifp, WIN(ifp)->mi_memwidth, x, y, pixelp, count);
}


/*
 * write count pixels from pixelp starting at xstart, ystart
 */
static ssize_t
wgl_write(struct fb *ifp, int xstart, int ystart, const unsigned char *pixelp, size_t count)
{
    ssize_t ret;
    int scanline_count;

    if (FB_DEBUG)
	printf("entering wgl_write\n");

    ret = fb_store_write(ifp, WIN(ifp)->mi_memwidth, xstart, ystart, pixelp, count);
    if (ret <= 0)
	return ret;

    scanline_count = fb_store_scanline_count(ifp, xstart, (size_t)ret);

    if ((ifp->i->if_mode & MODE_12MASK) == MODE_12DELAY_WRITES_TILL_FLUSH)
	return ret;

    if (!WGL(ifp)->use_ext_ctrl) {

	if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
	    fb_log("Warning, wgl_write: wglMakeCurrent unsuccessful.\n");
	}

	if (xstart + count <= (size_t)ifp->i->if_width) {
	    wgl_xmit_scanlines(ifp, ystart, 1, xstart, count);
	    if (WIN(ifp)->mi_doublebuffer) {
		SwapBuffers(WGL(ifp)->hdc);
	    } else if (WGL(ifp)->copy_flag) {
		/* repaint one scanline from backbuffer */
		backbuffer_to_screen(ifp, ystart);
	    }
	} else {
	    /* Normal case -- multi-pixel write */
	    if (WIN(ifp)->mi_doublebuffer) {
		/* refresh whole screen */
		wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
		SwapBuffers(WGL(ifp)->hdc);
	    } else {
		/* just write rectangle */
		wgl_xmit_scanlines(ifp, ystart, scanline_count, 0, ifp->i->if_width);
		if (WGL(ifp)->copy_flag) {
		    backbuffer_to_screen(ifp, -1);
		}
	    }
	}

	/* unattach context for other threads to use */
	wglMakeCurrent(NULL, NULL);
    }

    return ret;

}


/*
 * The task of this routine is to reformat the pixels into internal
 * form, and then arrange to have them sent to the screen separately.
 */
static int
wgl_writerect(struct fb *ifp,
	      int xmin,
	      int ymin,
	      int width,
	      int height,
	      const unsigned char *pp)
{
    int written;

    if (FB_DEBUG)
	printf("entering wgl_writerect\n");

    written = fb_store_writerect(ifp, WIN(ifp)->mi_memwidth,
	    xmin, ymin, width, height, pp, 0);
    if (written <= 0)
	return written;

    if ((ifp->i->if_mode & MODE_12MASK) == MODE_12DELAY_WRITES_TILL_FLUSH)
	return written;

    if (!WGL(ifp)->use_ext_ctrl) {
	if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
	    fb_log("Warning, wgl_writerect: wglMakeCurrent unsuccessful.\n");
	}

	if (WIN(ifp)->mi_doublebuffer) {
	    /* refresh whole screen */
	    wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
	    SwapBuffers(WGL(ifp)->hdc);
	} else {
	    /* just write rectangle*/
	    wgl_xmit_scanlines(ifp, ymin, height, xmin, width);
	    if (WGL(ifp)->copy_flag) {
		backbuffer_to_screen(ifp, -1);
	    }
	}

	/* unattach context for other threads to use */
	wglMakeCurrent(NULL, NULL);
    }

    return written;
}


/*
 * The task of this routine is to reformat the pixels into internal
 * form, and then arrange to have them sent to the screen separately.
 */
static int
wgl_bwwriterect(struct fb *ifp,
		int xmin,
		int ymin,
		int width,
		int height,
		const unsigned char *pp)
{
    int written;

    if (FB_DEBUG)
	printf("entering wgl_bwwriterect\n");

    written = fb_store_writerect(ifp, WIN(ifp)->mi_memwidth,
	    xmin, ymin, width, height, pp, 1);
    if (written <= 0)
	return written;

    if ((ifp->i->if_mode & MODE_12MASK) == MODE_12DELAY_WRITES_TILL_FLUSH)
	return written;

    if (!WGL(ifp)->use_ext_ctrl) {
	if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
	    fb_log("Warning, wgl_writerect: wglMakeCurrent unsuccessful.\n");
	}

	if (WIN(ifp)->mi_doublebuffer) {
	    /* refresh whole screen */
	    wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
	    SwapBuffers(WGL(ifp)->hdc);
	} else {
	    /* just write rectangle*/
	    wgl_xmit_scanlines(ifp, ymin, height, xmin, width);
	    if (WGL(ifp)->copy_flag) {
		backbuffer_to_screen(ifp, -1);
	    }
	}

	/* unattach context for other threads to use */
	wglMakeCurrent(NULL, NULL);
    }

    return written;
}


static int
wgl_rmap(struct fb *ifp, ColorMap *cmp)
{
    if (FB_DEBUG)
	printf("entering wgl_rmap\n");

    return fb_store_colormap_read(ifp, cmp);
}


static int
wgl_wmap(struct fb *ifp, const ColorMap *cmp)
{
    if (FB_DEBUG)
	printf("entering wgl_wmap\n");

    const int repaint = fb_store_colormap_write(ifp, cmp, &WIN(ifp)->mi_cmap_flag);

    if (!WGL(ifp)->use_ext_ctrl) {
	if (WGL(ifp)->soft_cmap_flag) {
	    /* if current and previous maps are linear, return */
	    if (!repaint) return 0;

	    /* Software color mapping, trigger a repaint */

	    if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc)==False) {
		fb_log("Warning, wgl_wmap: wglMakeCurrent unsuccessful.\n");
	    }

	    wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
	    if (WIN(ifp)->mi_doublebuffer) {
		SwapBuffers(WGL(ifp)->hdc);
	    } else if (WGL(ifp)->copy_flag) {
		backbuffer_to_screen(ifp, -1);
	    }

	    /* unattach context for other threads to use, also flushes */
	    wglMakeCurrent(NULL, NULL);
	} else {
	    /* Send color map to hardware */
	}
    }

    return 0;
}


static int
wgl_help(struct fb *ifp)
{
    struct modeflags *mfp;

    fb_log("Description: %s\n", ifp->i->if_type);
    fb_log("Device: %s\n", ifp->i->if_name);
    fb_log("Max width height: %d %d\n",
	   ifp->i->if_max_width,
	   ifp->i->if_max_height);
    fb_log("Default width height: %d %d\n",
	   ifp->i->if_width,
	   ifp->i->if_height);
    fb_log("Usage: /dev/wgl[option letters]\n");
    for (mfp = modeflags; mfp->c != '\0'; mfp++) {
	fb_log("   %c   %s\n", mfp->c, mfp->help);
    }

    fb_log("\nCurrent internal state:\n");
    fb_log("	mi_doublebuffer=%d\n", WIN(ifp)->mi_doublebuffer);
    fb_log("	mi_cmap_flag=%d\n", WIN(ifp)->mi_cmap_flag);
    fb_log("	wgl_nwindows=%d\n", wgl_nwindows);

    return 0;
}


static int
wgl_setcursor(struct fb *UNUSED(ifp),
	      const unsigned char *UNUSED(bits),
	      int UNUSED(xbits),
	      int UNUSED(ybits),
	      int UNUSED(xorig),
	      int UNUSED(yorig))
{
    return 0;
}


static int
wgl_cursor(struct fb *UNUSED(ifp), int UNUSED(mode), int UNUSED(x), int UNUSED(y))
{
    return 0;
}


/*
 * Given:
 * - the size of the viewport in pixels (vp_width, vp_height)
 * - the size of the framebuffer image (if_width, if_height)
 * - the current view center (if_xcenter, if_ycenter)
 * - the current zoom (if_xzoom, if_yzoom)
 *
 * Calculate:
 * - the position of the viewport in image space
 * (xscrmin, xscrmax, yscrmin, yscrmax)
 * - the portion of the image which is visible in the viewport
 * (xpixmin, xpixmax, ypixmin, ypixmax)
 */
static void
fb_clipper(struct fb *ifp)
{
    const int pixel_width = WGL(ifp)->copy_flag ? WGL(ifp)->vp_width : ifp->i->if_width;
    const int pixel_height = WGL(ifp)->copy_flag ? WGL(ifp)->vp_height : ifp->i->if_height;
    fb_store_clipper(ifp, WGL(ifp)->vp_width, WGL(ifp)->vp_height,
	pixel_width, pixel_height, &WGL(ifp)->clip);
}


/********************************/
/* Call back routines and so on */
/********************************/

static void
wgl_do_event(struct fb *ifp)
{
    MSG msg;
    (void)ifp;

    /* Dispatch all currently-pending messages without blocking.  Callers use
     * this as a non-blocking poll (they bu_snooze() between calls), so we must
     * not block waiting for a message the way GetMessage() would. */
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
	TranslateMessage(&msg);
	DispatchMessageW(&msg);
    }
}


static void
expose_callback(struct fb *ifp, int UNUSED(eventPtr))
{
    struct fb_clip *clp;

    if (FB_DEBUG)
	fb_log("entering expose_callback()\n");

    if (wglMakeCurrent(WGL(ifp)->hdc, WGL(ifp)->glxc) == False) {
	fb_log("Warning, libfb/expose_callback: wglMakeCurrent unsuccessful.\n");
    }

    if (WGL(ifp)->firstTime) {
	WGL(ifp)->firstTime = 0;

	/* just in case the configuration is double buffered but
	 * we want to pretend it's not
	 */

	if (!WIN(ifp)->mi_doublebuffer) {
	    glDrawBuffer(GL_FRONT);
	}

	if ((ifp->i->if_mode & MODE_4MASK) == MODE_4NODITH) {
	    glDisable(GL_DITHER);
	}

	/* set copy mode if possible and requested */
	if (WIN(ifp)->mi_doublebuffer &&
	    ((ifp->i->if_mode & MODE_11MASK)==MODE_11COPY)) {
	    /* Copy mode only works if there are two buffers to
	     * use. It conflicts with double buffering
	     */
	    WGL(ifp)->copy_flag = 1;
	    WIN(ifp)->mi_doublebuffer = 0;
	    WGL(ifp)->front_flag = 1;
	    glDrawBuffer(GL_FRONT);
	} else {
	    WGL(ifp)->copy_flag = 0;
	}

	WGL(ifp)->win_width=ifp->i->if_width;
	WGL(ifp)->win_height=ifp->i->if_height;

	/* clear entire window */
	glViewport(0, 0, WGL(ifp)->win_width, WGL(ifp)->win_height);
	glClearColor(0, 0, 0, 0);
	glClear(GL_COLOR_BUFFER_BIT);

	/* Set normal viewport size to minimum of actual window size
	 * and requested framebuffer size
	 */
	WGL(ifp)->vp_width = (WGL(ifp)->win_width < ifp->i->if_width) ?
	    WGL(ifp)->win_width : ifp->i->if_width;
	WGL(ifp)->vp_height = (WGL(ifp)->win_height < ifp->i->if_height) ?
	    WGL(ifp)->win_height : ifp->i->if_height;
	ifp->i->if_xcenter = WGL(ifp)->vp_width/2;
	ifp->i->if_ycenter = WGL(ifp)->vp_height/2;

	/* center viewport in window */
	WIN(ifp)->mi_xoff=(WGL(ifp)->win_width-WGL(ifp)->vp_width)/2;
	WIN(ifp)->mi_yoff=(WGL(ifp)->win_height-WGL(ifp)->vp_height)/2;
	glViewport(WIN(ifp)->mi_xoff,
		   WIN(ifp)->mi_yoff,
		   WGL(ifp)->vp_width,
		   WGL(ifp)->vp_height);
	/* initialize clipping planes and zoom */
	fb_clipper(ifp);
	clp = &(WGL(ifp)->clip);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrtho(clp->oleft, clp->oright, clp->obottom, clp->otop,
		-1.0, 1.0);
	glPixelZoom((float) ifp->i->if_xzoom, (float) ifp->i->if_yzoom);
    } else if ((WGL(ifp)->win_width > ifp->i->if_width) ||
	       (WGL(ifp)->win_height > ifp->i->if_height)) {
	/* clear whole buffer if window larger than framebuffer */
	if (WGL(ifp)->copy_flag && !WGL(ifp)->front_flag) {
	    glDrawBuffer(GL_FRONT);
	    glViewport(0, 0, WGL(ifp)->win_width,
		       WGL(ifp)->win_height);
	    glClearColor(0, 0, 0, 0);
	    glClear(GL_COLOR_BUFFER_BIT);
	    glDrawBuffer(GL_BACK);
	} else {
	    glViewport(0, 0, WGL(ifp)->win_width,
		       WGL(ifp)->win_height);
	    glClearColor(0, 0, 0, 0);
	    glClear(GL_COLOR_BUFFER_BIT);
	}
	/* center viewport */
	glViewport(WIN(ifp)->mi_xoff,
		   WIN(ifp)->mi_yoff,
		   WGL(ifp)->vp_width,
		   WGL(ifp)->vp_height);
    }

    /* repaint entire image */
    wgl_xmit_scanlines(ifp, 0, ifp->i->if_height, 0, ifp->i->if_width);
    if (WIN(ifp)->mi_doublebuffer) {
	SwapBuffers(WGL(ifp)->hdc);
    } else if (WGL(ifp)->copy_flag) {
	backbuffer_to_screen(ifp, -1);
    }

    if (FB_DEBUG) {
	int dbb, db, view[4], getster, getaux;
	glGetIntegerv(GL_VIEWPORT, view);
	glGetIntegerv(GL_DOUBLEBUFFER, &dbb);
	glGetIntegerv(GL_DRAW_BUFFER, &db);
	fb_log("Viewport: x %d y %d width %d height %d\n", view[0],
	       view[1], view[2], view[3]);
	fb_log("expose: double buffered: %d, draw buffer %d\n", dbb, db);
	fb_log("front %d\tback%d\n", GL_FRONT, GL_BACK);
	glGetIntegerv(GL_STEREO, &getster);
	glGetIntegerv(GL_AUX_BUFFERS, &getaux);
	fb_log("double %d, stereo %d, aux %d\n", dbb, getster, getaux);
    }

    /* unattach context for other threads to use */
    wglMakeCurrent(NULL, NULL);
}


int
wgl_configureWindow(struct fb *ifp, int width, int height)
{
    if (width == WGL(ifp)->win_width &&
	height == WGL(ifp)->win_height)
	return 1;

    if (wgl_getmem(ifp, width, height) < 0)
	return -1;

    ifp->i->if_width = ifp->i->if_max_width = width;
    ifp->i->if_height = ifp->i->if_max_height = height;
    WGL(ifp)->win_width = WGL(ifp)->vp_width = width;
    WGL(ifp)->win_height = WGL(ifp)->vp_height = height;
    ifp->i->if_zoomflag = 0;
    ifp->i->if_xzoom = 1;
    ifp->i->if_yzoom = 1;
    ifp->i->if_xcenter = width/2;
    ifp->i->if_ycenter = height/2;
    fb_clipper(ifp);

    return 0;
}


/* BACKBUFFER_TO_SCREEN - copy pixels from copy on the backbuffer to
 * the front buffer. Do one scanline specified by one_y, or whole
 * screen if one_y equals -1.
 */
static void
backbuffer_to_screen(struct fb *ifp, int one_y)
{
    struct fb_clip *clp;

    if (!(WGL(ifp)->front_flag)) {
	WGL(ifp)->front_flag = 1;
	glDrawBuffer(GL_FRONT);
	glMatrixMode(GL_PROJECTION);
	glPopMatrix();
	glPixelZoom((float) ifp->i->if_xzoom, (float) ifp->i->if_yzoom);
    }

    clp = &(WGL(ifp)->clip);

    if (one_y > clp->ypixmax) {
	return;
    } else if (one_y < 0) {
	/* do whole visible screen */

	/* Blank out area left of image */
	glColor3b(0, 0, 0);
	if (clp->xscrmin < 0) glRecti(
	    clp->xscrmin - CLIP_XTRA,
	    clp->yscrmin - CLIP_XTRA,
	    CLIP_XTRA,
	    clp->yscrmax + CLIP_XTRA);

	/* Blank out area below image */
	if (clp->yscrmin < 0) glRecti(
	    clp->xscrmin - CLIP_XTRA,
	    clp->yscrmin - CLIP_XTRA,
	    clp->xscrmax + CLIP_XTRA,
	    CLIP_XTRA);

	/* We are in copy mode, so we use vp_width rather than
	 * if_width
	 */
	/* Blank out area right of image */
	if (clp->xscrmax >= WGL(ifp)->vp_width) glRecti(
	    ifp->i->if_width - CLIP_XTRA,
	    clp->yscrmin - CLIP_XTRA,
	    clp->xscrmax + CLIP_XTRA,
	    clp->yscrmax + CLIP_XTRA);

	/* Blank out area above image */
	if (clp->yscrmax >= WGL(ifp)->vp_height) glRecti(
	    clp->xscrmin - CLIP_XTRA,
	    WGL(ifp)->vp_height - CLIP_XTRA,
	    clp->xscrmax + CLIP_XTRA,
	    clp->yscrmax + CLIP_XTRA);

	/* copy image from backbuffer */
	glRasterPos2i(clp->xpixmin, clp->ypixmin);
	glCopyPixels(WIN(ifp)->mi_xoff + clp->xpixmin,
		     WIN(ifp)->mi_yoff + clp->ypixmin,
		     clp->xpixmax - clp->xpixmin +1,
		     clp->ypixmax - clp->ypixmin +1,
		     GL_COLOR);


    } else if (one_y < clp->ypixmin) {
	return;
    } else {
	/* draw one scanline */
	glRasterPos2i(clp->xpixmin, one_y);
	glCopyPixels(WIN(ifp)->mi_xoff + clp->xpixmin,
		     WIN(ifp)->mi_yoff + one_y,
		     clp->xpixmax - clp->xpixmin +1,
		     1,
		     GL_COLOR);
    }
}




int
wgl_refresh(struct fb *ifp,
	    int x,
	    int y,
	    int w,
	    int h)
{
    int mm;
    struct fb_clip *clp;

    if (fb_store_refresh_rect(&x, &y, &w, &h) < 0)
	return BRLCAD_ERROR;

    glGetIntegerv(GL_MATRIX_MODE, &mm);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();

    fb_clipper(ifp);
    clp = &(WGL(ifp)->clip);
    glOrtho(clp->oleft, clp->oright, clp->obottom, clp->otop, -1.0, 1.0);
    glPixelZoom((float) ifp->i->if_xzoom, (float) ifp->i->if_yzoom);

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glViewport(0, 0, WGL(ifp)->win_width, WGL(ifp)->win_height);
    wgl_xmit_scanlines(ifp, y, h, x, w);
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(mm);

    if (!WGL(ifp)->use_ext_ctrl) {
	glFlush();
    }

    return 0;
}


/* This is the ONLY thing that we normally "export" */
struct fb_impl wgl_interface_impl = {
    0,			/* magic number slot */
    FB_WGL_MAGIC,
    wgl_open,		/* open device */
    wgl_open_existing,
    wgl_close_existing,
    wgl_get_fbps,
    wgl_put_fbps,
    wgl_close,		/* close device */
    wgl_clear,		/* clear device */
    wgl_read,		/* read pixels */
    wgl_write,		/* write pixels */
    wgl_rmap,		/* read colormap */
    wgl_wmap,		/* write colormap */
    wgl_view,		/* set view */
    wgl_getview,	/* get view */
    wgl_setcursor,	/* define cursor */
    wgl_cursor,		/* set cursor */
    fb_sim_getcursor,	/* get cursor */
    fb_sim_readrect,	/* read rectangle */
    wgl_writerect,	/* write rectangle */
    fb_sim_bwreadrect,
    wgl_bwwriterect,	/* write rectangle */
    wgl_configureWindow,
    wgl_refresh,
    wgl_poll,		/* process events */
    wgl_flush,		/* flush output */
    wgl_free,		/* free resources */
    wgl_help,		/* help message */
    "Microsoft Windows OpenGL",	/* device description */
    FB_XMAXSCREEN,	/* max width */
    FB_YMAXSCREEN,	/* max height */
    "/dev/wgl",		/* short device name */
    512,		/* default/current width */
    512,		/* default/current height */
    -1,			/* select file desc */
    -1,			/* file descriptor */
    1, 1,		/* zoom */
    256, 256,		/* window center */
    0, 0, 0,		/* cursor */
    PIXEL_NULL,		/* page_base */
    PIXEL_NULL,		/* page_curp */
    PIXEL_NULL,		/* page_endp */
    -1,			/* page_no */
    0,			/* page_dirty */
    0L,			/* page_curpos */
    0L,			/* page_pixels */
    0,			/* debug */
    50000,		/* refresh rate */
    NULL,
    NULL,
    0,
    NULL,
    {0}, /* u1 */
    {0}, /* u2 */
    {0}, /* u3 */
    {0}, /* u4 */
    {0}, /* u5 */
    {0}, /* u6 */
    0,   /* if_interactive */
    {{FB_EVENT_NONE, 0, 0, 0, 0, 0}}, /* if_equeue */
    0,   /* if_ehead */
    0    /* if_etail */
};

struct fb wgl_interface = { &wgl_interface_impl };

#ifdef DM_PLUGIN
static const struct fb_plugin finfo = { &wgl_interface };

COMPILER_DLLEXPORT const struct fb_plugin *fb_plugin_info(void)
{
    return &finfo;
}
#endif

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
