/*                        D Y L I B. H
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

#ifndef BU_DYLIB_H
#define BU_DYLIB_H

#include "common.h"

#ifdef HAVE_DLFCN_H
#  include <dlfcn.h>   /* for RTLD_* */
#endif

#include "bu/defines.h"


__BEGIN_DECLS


/**
 * @addtogroup bu_dylib
 *
 * @brief Dynamic Library functionality
 */
/** @{ */

#ifdef HAVE_DLOPEN
# define BU_RTLD_LAZY RTLD_LAZY
# define BU_RTLD_NOW RTLD_NOW
# define BU_RTLD_GLOBAL RTLD_GLOBAL
# define BU_RTLD_LOCAL RTLD_LOCAL
#else
# define BU_RTLD_LAZY 1
# define BU_RTLD_NOW 2
# define BU_RTLD_GLOBAL 0x100
# define BU_RTLD_LOCAL 0
#endif


/**
 * Load a dynamic library using the platform's loader.
 *
 * Returns an opaque handle on success or NULL on failure.  On platforms with
 * dlopen(), mode is a combination of BU_RTLD_* flags.  On Windows, mode is
 * ignored.  The caller owns a successful handle and must queue it exactly
 * once with bu_dlclose().
 */
BU_EXPORT extern void *bu_dlopen(const char *path, int mode);

/**
 * Resolve a symbol in a dynamic-library handle.
 *
 * Returns the symbol address or NULL.  The returned address is valid only
 * while its handle remains loaded.  A NULL symbol address can be valid on
 * platforms with dlopen(); callers that need to distinguish that case from a
 * lookup error must clear the dlerror state with bu_dlerror() before calling
 * bu_dlsym(), then call bu_dlerror() again afterward.
 */
BU_EXPORT extern void *bu_dlsym(void *handle, const char *symbol);

/**
 * Queue a dynamic-library handle for deferred unloading.
 *
 * This function intentionally does not unload immediately, to avoid
 * races with library destructors.  It transfers the handle to a process-wide
 * queue; callers must not queue the same handle again.  Returns 0 after
 * accepting a non-NULL handle or -1 for a NULL handle.  Call bu_dlunload() at
 * a safe point to perform the actual unloads.
 *
 * Calls to bu_dlclose() and bu_dlunload() must be externally serialized.
 */
BU_EXPORT extern int bu_dlclose(void *handle);

/**
 * Return the loader's last error message, when the platform supports it.
 *
 * The returned pointer is loader-owned and must not be freed.  Its contents
 * may be replaced by a later dynamic-loader operation or bu_dlerror() call.
 * Returns NULL when the platform does not provide an error message.
 */
BU_EXPORT extern const char *bu_dlerror(void);

/**
 * Unload all handles queued by bu_dlclose() in reverse queue order.
 *
 * Call only after all code and symbol pointers from queued handles are no
 * longer in use.  Returns 0 if every unload succeeds or non-zero if any fail.
 * Regardless of the return value, this clears the entire queue.
 */
BU_EXPORT extern int bu_dlunload(void);

/** @} */

__END_DECLS

#endif  /* BU_DYLIB_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
