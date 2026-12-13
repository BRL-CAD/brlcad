/*                  D M _ P L U G I N S . C P P
 * BRL-CAD
 *
 * Copyright (c) 2020-2026 United States Government as represented by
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
/** @file dm_plugins.cpp
 *
 * Logic for libdm plugin-based features
 *
 */

#include "common.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <initializer_list>
#include <set>
#include <string>
#include <cstdio>

#include "bu/app.h"
#include "bu/binding.h"
#include "bu/dylib.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/parse.h"
#include "bu/ptbl.h"
#include "bu/str.h"
#include "bu/vls.h"

#include "dm.h"
#include "./include/backends.h"
#include "./include/private.h"


static thread_local std::string fb_auth_override;
static thread_local bool fb_auth_override_set = false;
static thread_local std::string fb_tls_pin;
static thread_local bool fb_tls_pin_set = false;


extern "C" const char *
fb_auth_token_override(void)
{
    return fb_auth_override_set ? fb_auth_override.c_str() : NULL;
}


extern "C" const char *
fb_tls_pin_override(void)
{
    return fb_tls_pin_set ? fb_tls_pin.c_str() : NULL;
}


/* Requests for the X backend stay valid without an X plugin: "X" is then
 * served by tkswrast drawing the way X did, through the fast wireframe
 * path and without display lists (X never had them). */
static const char * const dm_x_type = "x";
static const char * const dm_x_replacement_type = "tkswrast";


/* Map key of the backend that serves a requested type. */
static std::string
dm_backend_key(const char *type)
{
    std::string key(type ? type : "");
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });

    const auto &backends = dm_backend_map();
    if (key == dm_x_type && backends.find(key) == backends.end())
	return dm_x_replacement_type;
    return key;
}


static void
dm_configure_x_replacement(struct dm *dmp)
{
    struct bu_vls settings = BU_VLS_INIT_ZERO;

    dmp->i->dm_displaylist = 0;
    bu_vls_strcpy(&settings, "fast_wireframe=1");
    if (bu_struct_parse(&settings, dm_get_vparse(dmp), (const char *)dm_get_mvars(dmp), NULL) < 0)
	bu_log("dm_open: unable to enable fast wireframe drawing for X\n");
    bu_vls_free(&settings);
}


extern "C" const char *
dm_resolve_type(const char *type)
{
    const auto &backends = dm_backend_map();
    std::map<std::string, const struct dm *>::const_iterator d_it = backends.find(dm_backend_key(type));
    if (d_it == backends.end())
	return type;
    return dm_get_name(d_it->second);
}


extern "C" struct bu_binding_set *
dm_binding_set(void)
{
    struct binding_owner {
	std::unique_ptr<struct bu_binding_set, decltype(&bu_binding_free)> bindings{bu_binding_create(), bu_binding_free};

	binding_owner()
	{
	    if (!bindings)
		return;
	    for (const char *context : {"dm", "fb"}) {
		struct bu_vls filename = BU_VLS_INIT_ZERO;
		bu_vls_sprintf(&filename, "%s_schema.json", context);
		const char *path = bu_dir(NULL, 0, BU_DIR_DATA, "bindings", bu_vls_cstr(&filename), NULL);
		int status = bu_binding_set_schema(bindings.get(), context, path);
		bu_vls_free(&filename);
		if (status < 0) {
		    bindings.reset();
		    return;
		}
	    }
	    const char *path = bu_dir(NULL, 0, BU_DIR_DATA, "bindings", "dm_bindings.json", NULL);
	    if (bu_binding_load(bindings.get(), path, BU_BINDING_DEFAULTS) < 0) {
		bindings.reset();
	    }
	}

    };
    static binding_owner owner;
    return owner.bindings.get();
}


extern "C" struct dm *
dm_open(void *ctx, void *interp, const char *type, int argc, const char *argv[])
{
    if (BU_STR_EQUIV(type, "nu") || BU_STR_EQUIV(type, "null")) {
	return dm_null.i->dm_open(ctx , interp, argc, argv);
    }

    const auto &backends = dm_backend_map();
    std::string key = dm_backend_key(type);
    std::map<std::string, const struct dm *>::const_iterator d_it = backends.find(key);
    if (d_it == backends.end()) {
	return DM_NULL;
    }

    const struct dm *d = d_it->second;
    struct dm *dmp = d->i->dm_open(ctx, interp, argc, argv);
    if (dmp && !BU_STR_EQUIV(type, key.c_str()))
	dm_configure_x_replacement(dmp);

    return dmp;
}


extern "C" int
dm_have_graphics()
{
    int ret = 0;

    const auto &backends = dm_backend_map();
    std::map<std::string, const struct dm *>::const_iterator d_it;

    for (d_it = backends.begin(); d_it != backends.end(); d_it++) {
	std::string key = d_it->first;
	const struct dm *d = d_it->second;
	if (dm_graphical(d)) {
	    ret = 1;
	    break;
	}
    }

    return ret;
}


extern "C" const char *
dm_graphics_system(const char *dmtype)
{
    const char *ret = NULL;

    dmtype = dm_resolve_type(dmtype);

    const auto &backends = dm_backend_map();
    std::map<std::string, const struct dm *>::const_iterator d_it;

    for (d_it = backends.begin(); d_it != backends.end(); d_it++) {
	std::string key = d_it->first;
	const struct dm *d = d_it->second;
	const char *dname = dm_get_dm_name(d);
	if (BU_STR_EQUIV(dmtype, dname)) {
	    ret = dm_get_graphics_system(d);
	    break;
	}
    }

    return ret;
}


static const char *priority_list[] = {"wgl", "ogl", "tkswrast", "X", NULL};


extern "C" void
dm_list_types(struct bu_vls *list, const char *separator)
{
    if (!list) {
	return;
    }

    if (!separator)
	separator = " ";

    const auto &backends = dm_backend_map();

    std::set<std::string> checked;

    /* First, do the priority list (Tcl/Tk client codes expect the reported output to be
     * in order of "most preferred" interface */
    int i = 0;
    const char *b = priority_list[i];
    while (b) {
	std::string key(b);
	std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
	checked.insert(key);
	std::map<std::string, const struct dm *>::const_iterator d_it = backends.find(key);
	if (d_it == backends.end()) {
	    i++;
	    b = priority_list[i];
	    continue;
	}
	const struct dm *d = d_it->second;
	const char *dname = dm_get_name(d);
	if (dname) {
	    if (strlen(bu_vls_cstr(list)) > 0)
		bu_vls_printf(list, "%s", separator);
	    bu_vls_printf(list, "%s", dname);
	}
	i++;
	b = priority_list[i];
    }

    /* Report anything not included in the priority list but still available */
    const char *cmd2 = getenv("DM_SWRAST");
    int report_swrast = 0;
    if (BU_STR_EQUAL(cmd2, "1"))
	report_swrast = 1;

    std::map<std::string, const struct dm *>::const_iterator d_it;
    for (d_it = backends.begin(); d_it != backends.end(); d_it++) {
	if (checked.find(d_it->first) != checked.end()) {
	    continue;
	}
	const struct dm *d = d_it->second;
	const char *dname = dm_get_name(d);
	if (dname) {
	    if (BU_STR_EQUAL(dname, "swrast") && !report_swrast)
		continue;
	    if (strlen(bu_vls_cstr(list)) > 0)
		bu_vls_printf(list, "%s", separator);
	    bu_vls_printf(list, "%s", dname);
	}
    }

    /* Null is always available */
    if (strlen(bu_vls_cstr(list)) > 0)
	bu_vls_printf(list, "%s", separator);
    bu_vls_strcat(list, "nu");
}


extern "C" int
dm_validXType(const char *dpy_string, const char *name)
{
    if (BU_STR_EQUIV(name, "nu") || BU_STR_EQUIV(name, "null")) {
	return 1;
    }

    const auto &backends = dm_backend_map();
    std::map<std::string, const struct dm *>::const_iterator d_it = backends.find(dm_backend_key(name));

    if (d_it == backends.end()) {
	return 0;
    }

    const char *cmd2 = getenv("DM_SWRAST");
    int report_swrast = 0;
    if (BU_STR_EQUAL(cmd2, "1"))
	report_swrast = 1;
    if (BU_STR_EQUAL(name, "swrast") && !report_swrast)
	return 0;

    const struct dm *d = d_it->second;
    int is_valid = d->i->dm_viable(dpy_string);

    return is_valid;
}


extern "C" int
dm_valid_type(const char *name, const char *dpy_string)
{
    return dm_validXType(dpy_string, name);
}


/**
 * dm_bestXType determines what mged will normally use as the default display
 * manager.  Checks if the display manager backend can work at runtime, if the
 * backend supports that check, and will report the "best" available WORKING
 * backend rather than simply the first one present in the list that is also
 * in the plugins directory.
 *
 * Defaults to "nu" if nothing else is found - nu is compiled into libdm itself
 * and thus always viable, even if no plugins can be found.
 */
extern "C" const char *
dm_bestXType(const char *dpy_string)
{
    const auto &backends = dm_backend_map();
    const char *ret = NULL;

    int i = 0;
    const char *b = priority_list[i];

    while (b) {
	std::string key(b);
	std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
	std::map<std::string, const struct dm *>::const_iterator d_it = backends.find(key);

	if (d_it == backends.end()) {
	    i++;
	    b = priority_list[i];
	    continue;
	}
	const struct dm *d = d_it->second;
	if (d->i->dm_viable(dpy_string) == 1) {
	    ret = b;
	    break;
	}
	i++;
	b = priority_list[i];
    }
    if (!ret)
	ret = "nu";

    return ret;
}


/**
 * dm_default_type suggests a display manager.  Checks if a plugin supplies the
 * specified backend type before reporting it, but does NOT perform a runtime
 * test to verify its suggestion will work (unlike dm_bestXType) before
 * reporting back.
 *
 * Defaults to "nu" if nothing else is found - nu is compiled into libdm itself
 * and thus always available, even if no plugins can be found.
 */
extern "C" const char *
dm_default_type()
{
    const auto &backends = dm_backend_map();
    const char *ret = NULL;

    int i = 0;
    const char *b = priority_list[i];

    while (b) {
	std::string key(b);
	std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
	std::map<std::string, const struct dm *>::const_iterator d_it = backends.find(key);

	if (d_it == backends.end()) {
	    i++;
	    b = priority_list[i];
	    continue;
	}
	ret = b;
	break;
    }
    if (!ret)
	ret = "nu";

    return ret;
}


extern "C" int
fb_set_interface(struct fb *ifp, const char *interface_type)
{
    if (!ifp)
	return 0;

    const auto &backends = fb_backend_map();
    std::map<std::string, const struct fb *>::const_iterator f_it;

    for (f_it = backends.begin(); f_it != backends.end(); f_it++) {
	const struct fb *f = f_it->second;
        if (bu_strncmp(interface_type, f->i->if_name+5, strlen(interface_type)) == 0) {
	    /* found it, copy its struct in */
            *ifp->i = *(f->i);
            return 1;
        }
    }

    return 0;
}


extern "C" struct fb_platform_specific *
fb_get_platform_specific(uint32_t magic)
{
    const auto &backends = fb_backend_map();
    std::map<std::string, const struct fb *>::const_iterator f_it;

    for (f_it = backends.begin(); f_it != backends.end(); f_it++) {
	const struct fb *f = f_it->second;
        if (magic == f->i->type_magic) {
            /* found it, get its specific struct */
            return f->i->if_existing_get(magic);
        }
    }

    return NULL;
}


extern "C" void
fb_put_platform_specific(struct fb_platform_specific *fb_p)
{
    if (!fb_p) return;

    const auto &backends = fb_backend_map();
    std::map<std::string, const struct fb *>::const_iterator f_it;

    for (f_it = backends.begin(); f_it != backends.end(); f_it++) {
	const struct fb *f = f_it->second;
	if (fb_p->magic == f->i->type_magic) {
	    f->i->if_existing_put(fb_p);
	    return;
	}
    }

    return;
}


#define Malloc_Bomb(_bytes_)                                    \
    fb_log("\"%s\"(%d) : allocation of %zu bytes failed.\n",    \
           __FILE__, __LINE__, _bytes_)

/**
 * True if the non-null string s is all digits
 */
static int
fb_totally_numeric(const char *s)
{
    if (!s || s[0] == '\0')
        return 0;

    while (*s) {
        if (*s < '0' || *s > '9')
            return 0;
        s++;
    }

    return 1;
}


/**
 * True if s starts with a Windows drive letter prefix.
 */
static int
fb_windows_drive_path(const char *s)
{
#ifdef HAVE_WINDOWS_H
    if (!s || s[0] == '\0')
	return 0;

    return std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':';
#else
    (void)s;
    return 0;
#endif
}


static int
fb_standard_stream_path(const char *path)
{
    return BU_STR_EQUAL(path, "-")
	|| BU_STR_EQUAL(path, "/dev/stdout")
	|| BU_STR_EQUAL(path, "/dev/stderr");
}


struct fb *
fb_open(const char *file, int width, int height)
{
    struct fb *ifp;
    int i = 0;
    const char *b;

    const auto &backends = fb_backend_map();
    std::map<std::string, const struct fb *>::const_iterator f_it;

    if (width < 0 || height < 0)
        return FB_NULL;

    ifp = (struct fb *)calloc(1, sizeof(struct fb));
    if (ifp == FB_NULL) {
        Malloc_Bomb(sizeof(struct fb));
        return FB_NULL;
    }
    ifp->i = (struct fb_impl *)calloc(1, sizeof(struct fb_impl));
    if (file == NULL || *file == '\0') {
        /* No name given, check environment variable first.     */
	file = (const char *)getenv("FB_FILE");

        if (!file || file[0] == '\0') {
            /* None set, use first valid device as default */
	    i = 0;
	    char device[1024] = {0};
	    snprintf(device, sizeof(device), "/dev/%s", priority_list[i]);
	    b = device;

	    while (priority_list[i]) {
		f_it = backends.find(std::string(b));
		if (f_it == backends.end()) {
		    i++;
		    snprintf(device, sizeof(device), "/dev/%s", priority_list[i]);
		    b = device;
		    continue;
		}
		if (dm_valid_type(priority_list[i], NULL) != 1) {
		    i++;
		    snprintf(device, sizeof(device), "/dev/%s", priority_list[i]);
		    b = device;
		    continue;
		}
		const struct fb *f = f_it->second;
		*ifp->i = *(f->i);          /* struct copy */
		file = ifp->i->if_name;
		goto found_interface;
	    }

            *ifp->i = *fb_null_interface.i; /* struct copy */
            file = ifp->i->if_name;
            goto found_interface;
        }
    }

    /*
     * Determine what type of hardware the device name refers to.
     *
     * "file" can in general look like: hostname:/pathname/devname#
     *
     * If we have a ':' assume the remote interface
     * (We don't check to see if it's us. Good for debugging.)
     * else strip out "/path/devname" and try to look it up in the
     * device array.  If we don't find it assume it's a file.
     */
    for (f_it = backends.begin(); f_it != backends.end(); f_it++) {
	if (bu_strncmp(file, f_it->first.c_str(), strlen(f_it->first.c_str())) == 0) {
	    break;
	}
    }
    if (f_it != backends.end()) {
	const struct fb *f = f_it->second;
	*ifp->i = *(f->i);        /* struct copy */
	goto found_interface;
    }


    /* Not in list, check special interfaces or disk files */
    /* "/dev/" protection! */
    if (bu_strncmp(file, "/dev/", 5) == 0 && !fb_standard_stream_path(file)) {
        fb_log("fb_open: no such device \"%s\".\n", file);
        free((void *) ifp);
        return FB_NULL;
    }

    if (fb_totally_numeric(file) ||
	(!fb_windows_drive_path(file) && strchr(file, ':') != NULL)) {
        /* We have a remote file name of the form <host>:<file>
         * or a port number (which assumes localhost) */
        *ifp->i = *remote_interface.i;
        goto found_interface;
    }

    /* Assume it's a disk file */
    if (_fb_disk_enable) {
        *ifp->i = *disk_interface.i;
    } else {
        fb_log("fb_open: no such device \"%s\".\n", file);
        free((void *) ifp);
        return FB_NULL;
    }

found_interface:
    /* Mark OK by filling in magic number */
    ifp->i->if_magic = FB_MAGIC;

    i = (*ifp->i->if_open)(ifp, file, width, height);
    if (i != 0) {
        ifp->i->if_magic = 0;           /* sanity */
        free((void *) ifp);

        if (i < 0)
            fb_log("fb_open: can't open device \"%s\", ret=%d.\n", file, i);
        else
            bu_exit(0, "Terminating early by request\n"); /* e.g., zap memory */

        return FB_NULL;
    }
    return ifp;
}


extern "C" struct fb *
fb_open_with_auth(const char *file, int width, int height, const char *auth_token)
{
    return fb_open_with_auth_and_tls(file, width, height, auth_token, NULL);
}


extern "C" struct fb *
fb_open_with_auth_and_tls(const char *file, int width, int height,
    const char *auth_token, const char *tls_pin)
{
    std::string previous_auth = fb_auth_override;
    std::string previous_pin = fb_tls_pin;
    bool previous_auth_set = fb_auth_override_set;
    bool previous_pin_set = fb_tls_pin_set;
    fb_auth_override = auth_token ? auth_token : "";
    fb_auth_override_set = auth_token != NULL;
    fb_tls_pin = tls_pin ? tls_pin : "";
    fb_tls_pin_set = tls_pin != NULL;
    struct fb *ifp = fb_open(file, width, height);
    fb_auth_override = previous_auth;
    fb_auth_override_set = previous_auth_set;
    fb_tls_pin = previous_pin;
    fb_tls_pin_set = previous_pin_set;
    return ifp;
}


extern "C" int
fb_is_remote_ipc(const struct fb *ifp)
{
    return ifp && ifp->i && ifp->i->type_magic == FB_REMOTE_MAGIC &&
	ifp->i->u2.l != 0;
}


/**
 * Generic Help.
 * Print out the list of available frame buffers.
 */
extern "C" int
fb_genhelp(void)
{
    const auto &backends = fb_backend_map();
    std::map<std::string, const struct fb *>::const_iterator f_it;

    for (f_it = backends.begin(); f_it != backends.end(); f_it++) {
	const struct fb *f = f_it->second;
	fb_log("%-12s  %s\n", f->i->if_name, f->i->if_type);
    }

    /* Print the ones not in the device list */
    fb_log("%-12s  %s\n",
           remote_interface.i->if_name,
           remote_interface.i->if_type);

    if (_fb_disk_enable) {
        fb_log("%-12s  %s\n",
               disk_interface.i->if_name,
               disk_interface.i->if_type);
    }

    return 0;
}


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
