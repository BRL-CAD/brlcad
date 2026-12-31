//
// Copyright (c) 2009-2013 Mikko Mononen memon@inside.org
//
// This software is provided 'as-is', without any express or implied
// warranty.  In no event will the authors be held liable for any damages
// arising from the use of this software.
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
// 2. Altered source versions must be plainly marked as such, and must not be
//    misrepresented as being the original software.
// 3. This notice may not be removed or altered from any source distribution.
//
// Revised and hardened for BRL-CAD.

#ifndef GLFONTSTASH_H
#define GLFONTSTASH_H

FONScontext* glfonsCreate(int width, int height, int flags);
void glfonsDelete(FONScontext* ctx);

unsigned int glfonsRGBA(unsigned char r, unsigned char g, unsigned char b, unsigned char a);

#endif

#ifdef GLFONTSTASH_IMPLEMENTATION

/* Windows' OpenGL 1.1 headers omit this OpenGL 1.2 token. */
#ifndef GL_CLAMP_TO_EDGE
#  define GL_CLAMP_TO_EDGE 0x812F
#endif

struct GLFONScontext {
	GLuint tex;
	int width, height;
};
typedef struct GLFONScontext GLFONScontext;

static int glfons__renderCreate(void* userPtr, int width, int height)
{
	GLFONScontext* gl = (GLFONScontext*)userPtr;
	GLuint texture = 0;
	GLint maximum = 0;
	if (!gl || width < 2 || height < 2) return 0;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
	if (maximum > 0 && (width > maximum || height > maximum)) return 0;
	/* Create the replacement before releasing a usable existing texture. */
	glGenTextures(1, &texture);
	if (!texture) return 0;
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, width, height, 0,
		     GL_ALPHA, GL_UNSIGNED_BYTE, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	if (gl->tex != 0)
		glDeleteTextures(1, &gl->tex);
	gl->tex = texture;
	gl->width = width;
	gl->height = height;
	return 1;
}

static int glfons__renderResize(void* userPtr, int width, int height)
{
	// Reuse create to resize too.
	return glfons__renderCreate(userPtr, width, height);
}

static void glfons__renderUpdate(void* userPtr, int* rect, const unsigned char* data)
{
	GLFONScontext* gl = (GLFONScontext*)userPtr;
	if (!gl || !rect || !data || rect[0] < 0 || rect[1] < 0 ||
	    rect[2] > gl->width || rect[3] > gl->height ||
	    rect[0] >= rect[2] || rect[1] >= rect[3])
		return;
	int w = rect[2] - rect[0];
	int h = rect[3] - rect[1];

	if (gl->tex == 0) return;
	glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
	glBindTexture(GL_TEXTURE_2D, gl->tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT,1);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, gl->width);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, rect[0]);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, rect[1]);
	glTexSubImage2D(GL_TEXTURE_2D, 0, rect[0], rect[1], w, h, GL_ALPHA,GL_UNSIGNED_BYTE, data);
	glPopClientAttrib();
}

static void glfons__renderDraw(void* userPtr, const float* verts, const float* tcoords, const unsigned int* colors, int nverts)
{
	GLFONScontext* gl = (GLFONScontext*)userPtr;
	if (!gl || !verts || !tcoords || !colors || nverts <= 0 ||
	    gl->tex == 0)
		return;
	glBindTexture(GL_TEXTURE_2D, gl->tex);
	glEnable(GL_TEXTURE_2D);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);

	glVertexPointer(2, GL_FLOAT, sizeof(float)*2, verts);
	glTexCoordPointer(2, GL_FLOAT, sizeof(float)*2, tcoords);
	glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(unsigned int), colors);

	glDrawArrays(GL_TRIANGLES, 0, nverts);

	glDisable(GL_TEXTURE_2D);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
}

static void glfons__renderDelete(void* userPtr)
{
	GLFONScontext* gl = (GLFONScontext*)userPtr;
	if (gl) {
		if (gl->tex != 0)
			glDeleteTextures(1, &gl->tex);
		gl->tex = 0;
		free(gl);
	}
}

static void glfons__handleError(void* userPtr, int error, int value)
{
	FONScontext* stash = (FONScontext*)userPtr;
	GLint maximum = 0;
	int width, height, nextWidth, nextHeight;
	if (!stash || error != FONS_ATLAS_FULL) return;
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
	if (maximum < 2) return;
	fonsGetAtlasSize(stash, &width, &height);
	nextWidth = width;
	nextHeight = height;
	if (value > width || value > height) {
		while (nextWidth < value && nextWidth <= maximum/2)
			nextWidth *= 2;
		while (nextHeight < value && nextHeight <= maximum/2)
			nextHeight *= 2;
	} else if (width <= height && width <= maximum/2) {
		nextWidth *= 2;
	} else if (height <= maximum/2) {
		nextHeight *= 2;
	}
	if (nextWidth <= maximum && nextHeight <= maximum &&
	    (nextWidth != width || nextHeight != height))
		(void)fonsExpandAtlas(stash, nextWidth, nextHeight);
}


FONScontext* glfonsCreate(int width, int height, int flags)
{
	GLFONScontext* gl = (GLFONScontext*)calloc(1, sizeof(GLFONScontext));
	FONSparams params;
	FONScontext* stash;
	if (!gl) return NULL;
	memset(&params, 0, sizeof(params));
	params.width = width;
	params.height = height;
	params.flags = (unsigned char)flags;
	params.renderCreate = glfons__renderCreate;
	params.renderResize = glfons__renderResize;
	params.renderUpdate = glfons__renderUpdate;
	params.renderDraw = glfons__renderDraw;
	params.renderDelete = glfons__renderDelete;
	params.userPtr = gl;

	/* fonsCreateInternal owns the renderer object, even on failure. */
	stash = fonsCreateInternal(&params);
	if (stash)
		fonsSetErrorCallback(stash, glfons__handleError, stash);
	return stash;
}

void glfonsDelete(FONScontext* ctx)
{
	if (!ctx)
		return;

	fonsDeleteInternal(ctx);
}

unsigned int glfonsRGBA(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
	return (unsigned int)r | ((unsigned int)g << 8) |
	       ((unsigned int)b << 16) | ((unsigned int)a << 24);
}

#endif
