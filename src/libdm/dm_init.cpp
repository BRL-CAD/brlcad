/*                     D M _ I N I T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2019-2026 United States Government as represented by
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
/** @file dm_init.cpp
 *
 * Discover display and framebuffer backends on first use.
 */

#include "common.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "bu/defines.h"
#include "bu/app.h"
#include "bu/binding.h"
#include "bu/dylib.h"
#include "bu/file.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "bu/vls.h"

#include "./include/backends.h"
#include "./include/private.h"
#include "dm_builtin.h"

bool
dm_plugin_scan_allowed()
{
    static const bool allowed = []() {
	return !BU_STR_EQUAL(getenv("BRLCAD_NO_PLUGIN_SCAN"), "1") &&
	    !BU_STR_EQUAL(getenv("DM_NO_PLUGIN_SCAN"), "1");
    }();
    return allowed;
}

namespace {

static std::string
display_key(const struct dm *backend)
{
    std::string key(dm_get_name(backend));
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
    return key;
}

struct dm_backend_registry {
    std::map<std::string, const struct dm *> display;
    std::map<std::string, const struct fb *> framebuffer;
    std::set<void *> handles;
    struct bu_vls messages = BU_VLS_INIT_ZERO;

    dm_backend_registry()
    {
	const char *dm_schema = bu_dir(NULL, 0, BU_DIR_DATA, "bindings", "dm_schema.json", NULL);
	if (dm_schema)
	    bu_binding_register_schema("dm", dm_schema);
	const char *fb_schema = bu_dir(NULL, 0, BU_DIR_DATA, "bindings", "fb_schema.json", NULL);
	if (fb_schema)
	    bu_binding_register_schema("fb", fb_schema);

	/* Built-ins must be ready before a plugin constructor can call back. */
	for (const auto *backend : builtin_displays)
	    display[display_key(backend)] = backend;
	for (const auto *backend : builtin_framebuffers)
	    framebuffer[fb_get_name(backend)] = backend;
    }

    ~dm_backend_registry()
    {
	display.clear();
	framebuffer.clear();
	for (auto handle = handles.rbegin(); handle != handles.rend(); ++handle)
	    bu_dlclose(*handle);
	bu_vls_free(&messages);
    }
};


static int
scan_plugins(struct dm_backend_registry &registry)
{
    int status = BRLCAD_OK;
    int plugin_load_mode = BU_RTLD_NOW;
#ifdef RTLD_DEEPBIND
    /* A display plugin may intentionally carry an OpenGL implementation that
     * differs from the host process.  Prefer its dependency scope so an
     * embedded OSMesa backend cannot intercept another backend's symbols. */
    /* AddressSanitizer rejects this flag, including in instrumented hosts. */
    if (!bu_dlsym(RTLD_DEFAULT, "__asan_init"))
	plugin_load_mode |= RTLD_DEEPBIND;
#endif

    const char *ppath = bu_dir(NULL, 0, BU_DIR_LIBEXEC, "dm", NULL);
    if (!ppath)
	return BRLCAD_OK;
    char **dm_filenames = NULL;
    struct bu_vls plugin_pattern = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&plugin_pattern, "*%s", DM_PLUGIN_SUFFIX);
    size_t dm_nfiles = bu_file_list(ppath, bu_vls_cstr(&plugin_pattern), &dm_filenames);

    for (size_t i = 0; i < dm_nfiles; i++) {
	char pfile[MAXPATHLEN] = {0};
	bu_dir(pfile, MAXPATHLEN, BU_DIR_LIBEXEC, "dm", dm_filenames[i], NULL);
	void *dl_handle;
	bool dm_without_fb = false;

	dl_handle = bu_dlopen(pfile, plugin_load_mode);
	if (!dl_handle) {
	    status = BRLCAD_ERROR;
	    const char * const error_msg = bu_dlerror();
	    if (error_msg)
		bu_vls_printf(&registry.messages, "%s\n", error_msg);

	    bu_vls_printf(&registry.messages, "Unable to dynamically load '%s' (skipping)\n", pfile);
	    continue;
	}

	{
	    const char *psymbol = "dm_plugin_info";
	    void *info_val = bu_dlsym(dl_handle, psymbol);
	    const struct dm_plugin *(*plugin_info)() = (const struct dm_plugin *(*)())(intptr_t)info_val;
	    if (!plugin_info) {
		status = BRLCAD_ERROR;
		const char * const error_msg = bu_dlerror();

		if (error_msg)
		    bu_vls_printf(&registry.messages, "%s\n", error_msg);

		bu_vls_printf(&registry.messages, "Unable to load symbols from '%s' (skipping)\n", pfile);
		bu_vls_printf(&registry.messages, "Could not find '%s' symbol in plugin\n", psymbol);
		bu_dlclose(dl_handle);
		continue;
	    }

	    const struct dm_plugin *plugin = plugin_info();

	    if (!plugin) {
		status = BRLCAD_ERROR;
		bu_vls_printf(&registry.messages, "Invalid plugin encountered from '%s' (skipping)\n", pfile);
		bu_dlclose(dl_handle);
		continue;
	    }

	    if (*((const uint32_t *)(plugin)) != (uint32_t)(DM_API)) {
		status = BRLCAD_ERROR;
		bu_vls_printf(&registry.messages, "Plugin version %d of '%s' differs from %d (skipping)\n", *((const uint32_t *)(plugin)), pfile, DM_API);
		bu_dlclose(dl_handle);
		continue;
	    }

	    if (!plugin->p) {
		status = BRLCAD_ERROR;
		bu_vls_printf(&registry.messages, "Invalid plugin encountered from '%s' (skipping)\n", pfile);
		bu_dlclose(dl_handle);
		continue;
	    }

	    const struct dm *d = plugin->p;
	    const char *dname = dm_get_name(d);
	    if (!dname) {
		status = BRLCAD_ERROR;
		bu_vls_printf(&registry.messages, "Warning - file '%s' does not provide a display manager name (?), skipping\n", pfile);
		bu_dlclose(dl_handle);
		continue;
	    }
	    std::string key = display_key(d);
	    dm_without_fb = (key == "extgl" || key == "plot" || key == "ps" || key == "tkswrast");
	    if (registry.display.find(key) != registry.display.end()) {
		bu_vls_printf(&registry.messages, "Warning - file '%s' provides backend '%s' but that backend has already been loaded, skipping\n", pfile, dname);
		bu_dlclose(dl_handle);
		continue;
	    }
	    registry.handles.insert(dl_handle);
	    registry.display[key] = d;
	}

	/* A display plugin may also supply a framebuffer. */
	{
	    const char *psymbol = "fb_plugin_info";
	    void *info_val = bu_dlsym(dl_handle, psymbol);
	    const struct fb_plugin *(*plugin_info)() = (const struct fb_plugin *(*)())(intptr_t)info_val;
	    if (!plugin_info) {
		const char * const error_msg = bu_dlerror();

		/* These backends intentionally have no framebuffer implementation. */
		if (dm_without_fb)
		    continue;

		status = BRLCAD_ERROR;

		if (error_msg)
		    bu_vls_printf(&registry.messages, "%s\n", error_msg);

		bu_vls_printf(&registry.messages, "Unable to load symbols from '%s' (skipping)\n", pfile);
		bu_vls_printf(&registry.messages, "Could not find '%s' symbol in plugin\n", psymbol);
		continue;
	    }

	    const struct fb_plugin *plugin = plugin_info();

	    if (!plugin || !plugin->p) {
		status = BRLCAD_ERROR;
		bu_vls_printf(&registry.messages, "Invalid plugin encountered from '%s' (skipping)\n", pfile);
		continue;
	    }

	    const struct fb *f = plugin->p;
	    const char *fname = fb_get_name(f);
	    if (!fname) {
		status = BRLCAD_ERROR;
		bu_vls_printf(&registry.messages, "Plugin '%s' has no framebuffer name (skipping)\n", pfile);
		continue;
	    }
	    std::string key(fname);
	    auto existing = registry.framebuffer.find(key);
	    if (existing != registry.framebuffer.end()) {
		/* Plugins may publish their own copies of built-in interfaces. */
		auto builtin = std::find(std::begin(builtin_framebuffers),
			std::end(builtin_framebuffers), existing->second);
		if (builtin == std::end(builtin_framebuffers) && existing->second != f)
		    bu_vls_printf(&registry.messages, "Warning - file '%s' provides framebuffer backend '%s' but that backend has already been loaded, skipping\n", pfile, fname);
		continue;
	    }
	    registry.framebuffer[key] = f;
	}


    }
    bu_argv_free(dm_nfiles, dm_filenames);
    bu_vls_free(&plugin_pattern);
    return status;
}


static struct dm_backend_registry &
builtin_registry()
{
    static struct dm_backend_registry registry;
    return registry;
}

static thread_local bool scanning_plugins = false;

static struct dm_backend_registry &
backend_registry()
{
    struct dm_backend_registry &registry = builtin_registry();
    /* Plugin constructors can query built-ins and earlier plugins without
     * restarting discovery or waiting for their own scan to finish. */
    if (!scanning_plugins) {
	static std::once_flag auto_scan_once;
	std::call_once(auto_scan_once, []() {
	    if (dm_plugin_scan_allowed())
		(void)dm_load_plugins();
	});
    }
    return registry;
}

} // namespace


int
dm_load_plugins(void)
{
    if (scanning_plugins)
	return BRLCAD_ERROR;

    static std::once_flag scan_once;
    static int status = BRLCAD_OK;
    std::call_once(scan_once, []() {
	scanning_plugins = true;
	try {
	    status = scan_plugins(builtin_registry());
	} catch (...) {
	    scanning_plugins = false;
	    throw;
	}
	scanning_plugins = false;
    });
    return status;
}


const std::map<std::string, const struct dm *> &
dm_backend_map()
{
    return backend_registry().display;
}


const std::map<std::string, const struct fb *> &
fb_backend_map()
{
    return backend_registry().framebuffer;
}


const char *
dm_init_msgs()
{
    return bu_vls_cstr(&backend_registry().messages);
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
