/*                       F B _ W I N D O W . C P P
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
/** @file fb_window.cpp
 * Runtime providers keep toolkit windows outside rendering backends.
 */
#include "common.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/dylib.h"
#include "bu/file.h"
#include "bu/malloc.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "dm.h"
#include "include/fb_window.h"
#include "include/backends.h"

namespace {
struct window_provider {
    struct fb_window_provider callbacks;
    size_t active = 0;
};

struct window_registry {
    std::mutex mutex;
    std::map<std::string, window_provider> providers;
    std::vector<void *> modules;

    ~window_registry()
    {
	providers.clear();
	for (auto module = modules.rbegin(); module != modules.rend(); ++module)
	    bu_dlclose(*module);
    }
};

window_registry &
registry()
{
    static window_registry instance;
    return instance;
}

std::string
backend_key(const char *backend)
{
    std::string key(backend ? backend : "");
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
    return key;
}

bool
same_provider(const struct fb_window_provider &left, const struct fb_window_provider &right)
{
    return left.data == right.data && left.create == right.create &&
	left.update == right.update && left.poll == right.poll &&
	left.wait == right.wait && left.destroy == right.destroy;
}

void
load_frontends()
{
    /* Loading is deferred until a standalone window is requested. */
    if (!dm_plugin_scan_allowed())
	return;
    static std::once_flag once;
    static thread_local bool loading = false;
    if (loading)
	return;
    std::call_once(once, []() {
	loading = true;
	struct loading_guard {
	    ~loading_guard() { loading = false; }
	} guard;
	char **files = NULL;
	const char *directory = bu_dir(NULL, 0, BU_DIR_LIBEXEC, "dm-window", NULL);
	struct bu_vls pattern = BU_VLS_INIT_ZERO;
	bu_vls_printf(&pattern, "*%s", DM_PLUGIN_SUFFIX);
	const size_t count = directory ? bu_file_list(directory, bu_vls_cstr(&pattern), &files) : 0;
	bu_vls_free(&pattern);
	for (size_t i = 0; i < count; ++i) {
	    char path[MAXPATHLEN];
	    bu_dir(path, sizeof(path), BU_DIR_LIBEXEC, "dm-window", files[i], NULL);
	    void *module = bu_dlopen(path, BU_RTLD_NOW);
	    if (!module) {
		const char *error = bu_dlerror();
		fb_log("Unable to load framebuffer window provider %s: %s\n", files[i], error ? error : "unknown loader error");
		continue;
	    }
	    auto initialize = reinterpret_cast<int (*)()>(reinterpret_cast<intptr_t>(bu_dlsym(module, "fb_window_provider_init")));
	    if (!initialize) {
		bu_dlclose(module);
		fb_log("Framebuffer window provider %s has no initializer\n", files[i]);
		continue;
	    }
	    /* An initializer can register callbacks before reporting an error. */
	    registry().modules.push_back(module);
	    if (initialize() != BRLCAD_OK)
		fb_log("Framebuffer window provider %s could not register\n", files[i]);
	}
	bu_argv_free(count, files);
    });
}

window_provider *
acquire_provider(const std::string &key)
{
    auto &state = registry();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto found = state.providers.find(key);
    if (found == state.providers.end())
	return NULL;
    ++found->second.active;
    return &found->second;
}

void
release_provider(window_provider *provider)
{
    std::lock_guard<std::mutex> lock(registry().mutex);
    --provider->active;
}
}

struct fb_window {
    window_provider *provider;
    void *handle;
    struct dm *display;
};

extern "C" int
fb_register_window_provider(const char *backend, const struct fb_window_provider *provider)
{
    const std::string key = backend_key(backend);
    if (key.empty() || !provider || provider->api_version != FB_WINDOW_API_VERSION ||
	!provider->create || !provider->destroy)
	return BRLCAD_ERROR;
    auto &state = registry();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto existing = state.providers.find(key);
    if (existing != state.providers.end())
	return same_provider(existing->second.callbacks, *provider) ? BRLCAD_OK : BRLCAD_ERROR;
    state.providers[key].callbacks = *provider;
    return BRLCAD_OK;
}

extern "C" int
fb_unregister_window_provider(const char *backend)
{
    auto &state = registry();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto found = state.providers.find(backend_key(backend));
    if (found == state.providers.end() || found->second.active)
	return BRLCAD_ERROR;
    state.providers.erase(found);
    return BRLCAD_OK;
}

extern "C" struct fb_window *
fb_window_open(const char *backend, struct fb *fbp, int width, int height)
{
    const std::string key = backend_key(backend);
    if (key.empty() || !fbp || width <= 0 || height <= 0)
	return NULL;
    window_provider *provider = acquire_provider(key);
    if (!provider) {
	load_frontends();
	provider = acquire_provider(key);
    }
    if (!provider) {
	fb_log("No standalone window provider registered for %s\n", backend);
	return NULL;
    }
    struct fb_window *window;
    BU_GET(window, struct fb_window);
    window->provider = provider;
    const auto &callbacks = provider->callbacks;
    if (callbacks.create(callbacks.data, fbp, width, height, &window->handle, &window->display) != BRLCAD_OK ||
	!window->handle || !window->display) {
	fb_window_free(window);
	return NULL;
    }
    return window;
}

extern "C" struct dm *
fb_window_dm(struct fb_window *window)
{
    return window ? window->display : NULL;
}

extern "C" void
fb_window_update(struct fb_window *window)
{
    if (window && window->provider->callbacks.update)
	window->provider->callbacks.update(window->handle);
}

extern "C" int
fb_window_poll(struct fb_window *window)
{
    if (window && window->provider->callbacks.poll)
	return window->provider->callbacks.poll(window->handle);
    return BRLCAD_OK;
}

extern "C" int
fb_window_close(struct fb_window *window)
{
    if (!window)
	return BRLCAD_OK;
    if (window->provider->callbacks.wait && window->provider->callbacks.wait(window->handle) != BRLCAD_OK)
	return BRLCAD_ERROR;
    fb_window_free(window);
    return BRLCAD_OK;
}

extern "C" void
fb_window_free(struct fb_window *window)
{
    if (!window)
	return;
    if (window->handle)
	window->provider->callbacks.destroy(window->handle);
    release_provider(window->provider);
    BU_PUT(window, struct fb_window);
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
