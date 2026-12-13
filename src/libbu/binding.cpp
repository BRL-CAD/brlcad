/*                      B I N D I N G . C P P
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

#include "common.h"

#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "bu/binding.h"
#include "bu/log.h"
#include "bu/str.h"
#include "json.hpp"

namespace bu_binding_detail {

enum {
    binding_unicode_max = 0x10ffff,
    binding_utf16_high_first = 0xd800,
    binding_utf16_low_first = 0xdc00,
    binding_utf16_surrogate_last = 0xdfff,
    binding_utf16_pair_base = 0x10000,
    binding_utf16_payload_bits = 10
};

using binding_json = nlohmann::json;
constexpr int binding_format_version = 1;
constexpr unsigned int binding_modifiers = BU_BINDING_MOD_SHIFT |
    BU_BINDING_MOD_CONTROL | BU_BINDING_MOD_ALT | BU_BINDING_MOD_META;

struct binding_rule {
    enum bu_binding_event_type type = BU_BINDING_EVENT_NONE;
    std::string key;
    int button = BU_BINDING_NO_BUTTON;
    bool exact_modifiers = false;
    unsigned int modifiers = BU_BINDING_MOD_NONE;
    std::string action;

    int specificity() const
    {
	return (!key.empty() ? 1 : 0) +
	    (button != BU_BINDING_NO_BUTTON ? 1 : 0) +
	    (exact_modifiers ? 1 : 0);
    }
};

using binding_contexts = std::map<std::string, std::vector<binding_rule>>;
using binding_catalogs = std::map<std::string, std::set<std::string>>;

static void
require_binding(bool valid, const std::string &message)
{
    if (!valid)
	throw std::runtime_error(message);
}

static binding_json
read_binding_document(const char *path)
{
    require_binding(path && path[0], "missing configuration path");
    std::ifstream file(path);
    require_binding(file.is_open(), std::string("cannot open ") + path);
    binding_json document;
    file >> document;
    require_binding(!file.bad(), std::string("cannot read ") + path);
    return document;
}

static enum bu_binding_event_type
binding_event_type(const std::string &name)
{
    static const std::array<const char *, BU_BINDING_MOUSE_WHEEL + 1> names = {
	"", "key-press", "key-release", "mouse-press", "mouse-release",
	"mouse-move", "mouse-wheel"
    };
    for (size_t i = 1; i < names.size(); ++i) {
	if (name == names[i])
	    return static_cast<enum bu_binding_event_type>(i);
    }
    throw std::runtime_error("unknown event type: " + name);
}

static unsigned int
binding_modifier(const std::string &name)
{
    if (name == "Shift") return BU_BINDING_MOD_SHIFT;
    if (name == "Control") return BU_BINDING_MOD_CONTROL;
    if (name == "Alt") return BU_BINDING_MOD_ALT;
    if (name == "Meta") return BU_BINDING_MOD_META;
    throw std::runtime_error("unknown modifier: " + name);
}

static binding_contexts
parse_binding_document(const binding_json &document, const binding_catalogs &catalogs)
{
    require_binding(document.is_object(), "configuration must be an object");
    if (document.contains("version"))
	require_binding(document["version"].is_number_integer() && document["version"] == binding_format_version,
	    "unsupported binding format version");
    require_binding(document.contains("contexts") && document["contexts"].is_object(), "missing contexts object");
    binding_contexts contexts;
    for (const auto &context : document["contexts"].items()) {
	require_binding(!context.key().empty(), "empty context name");
	const auto &value = context.value();
	require_binding(value.is_object() && value.contains("bindings") && value["bindings"].is_array(),
	    "context " + context.key() + " needs a bindings array");
	auto &rules = contexts[context.key()];
	for (const auto &entry : value["bindings"]) {
	    require_binding(entry.is_object() && entry.contains("match") && entry["match"].is_object() &&
		entry.contains("action"), "binding needs a match object and action");
	    binding_rule rule;
	    const auto &match = entry["match"];
	    require_binding(match.contains("type") && match["type"].is_string(), "match needs an event type");
	    rule.type = binding_event_type(match["type"].get<std::string>());
	    for (const auto &field : match.items())
		require_binding(field.key() == "type" || field.key() == "key" || field.key() == "button" ||
		    field.key() == "modifiers", "unknown match field: " + field.key());
	    if (match.contains("key")) {
		require_binding(match["key"].is_string(), "key must be a string");
		rule.key = match["key"].get<std::string>();
		require_binding(!rule.key.empty() && (rule.type == BU_BINDING_KEY_PRESS || rule.type == BU_BINDING_KEY_RELEASE),
		    "key matches require a nonempty key and keyboard event");
	    }
	    if (match.contains("button")) {
		require_binding(match["button"].is_number_integer() && match["button"] >= BU_BINDING_BUTTON_LEFT &&
		    match["button"] <= BU_BINDING_BUTTON_FORWARD, "button must be a supported button integer");
		require_binding(rule.type == BU_BINDING_MOUSE_PRESS || rule.type == BU_BINDING_MOUSE_RELEASE ||
		    rule.type == BU_BINDING_MOUSE_MOVE, "button matches require a mouse button or motion event");
		rule.button = match["button"].get<int>();
	    }
	    if (match.contains("modifiers")) {
		require_binding(match["modifiers"].is_array(), "modifiers must be an array");
		rule.exact_modifiers = true;
		for (const auto &modifier : match["modifiers"]) {
		    require_binding(modifier.is_string(), "modifier must be a string");
		    unsigned int flag = binding_modifier(modifier.get<std::string>());
		    require_binding(!(rule.modifiers & flag), "duplicate modifier");
		    rule.modifiers |= flag;
		}
	    }
	    require_binding(entry["action"].is_null() || entry["action"].is_string(), "action must be a string or null");
	    if (!entry["action"].is_null()) {
		rule.action = entry["action"].get<std::string>();
		require_binding(!rule.action.empty(), "empty action name");
		auto catalog = catalogs.find(context.key());
		require_binding(catalog == catalogs.end() || catalog->second.count(rule.action),
		    "unknown action in " + context.key() + ": " + rule.action);
	    }
	    rules.push_back(std::move(rule));
	}
    }
    return contexts;
}

static const binding_rule *
match_binding(const binding_contexts &contexts, const char *context, const struct bu_binding_event &event)
{
    auto found = contexts.find(context);
    if (found == contexts.end())
	return nullptr;
    const binding_rule *best = nullptr;
    for (const auto &rule : found->second) {
	if (rule.type != event.type || (!rule.key.empty() && (!event.key || rule.key != event.key)) ||
	    (rule.button != BU_BINDING_NO_BUTTON && rule.button != event.button) ||
	    (rule.exact_modifiers && rule.modifiers != event.modifiers))
	    continue;
	if (!best || rule.specificity() > best->specificity())
	    best = &rule;
    }
    return best;
}

} // namespace bu_binding_detail

int
bu_binding_key_utf8(unsigned int scalar, char key[BU_BINDING_KEY_CAPACITY])
{
    using namespace bu_binding_detail;
    if (!key)
	return 0;
    if (scalar < ' ' || (scalar >= 0x7f && scalar <= 0x9f) || scalar > binding_unicode_max ||
	(scalar >= binding_utf16_high_first && scalar <= binding_utf16_surrogate_last))
	return 0;
    if (scalar >= 'a' && scalar <= 'z')
	scalar = scalar - 'a' + 'A';
    if (scalar <= 0x7f) {
	key[0] = (char)scalar;
	key[1] = '\0';
    } else if (scalar <= 0x7ff) {
	key[0] = (char)(0xc0 | (scalar >> 6));
	key[1] = (char)(0x80 | (scalar & 0x3f));
	key[2] = '\0';
    } else if (scalar <= 0xffff) {
	key[0] = (char)(0xe0 | (scalar >> 12));
	key[1] = (char)(0x80 | ((scalar >> 6) & 0x3f));
	key[2] = (char)(0x80 | (scalar & 0x3f));
	key[3] = '\0';
    } else {
	key[0] = (char)(0xf0 | (scalar >> 18));
	key[1] = (char)(0x80 | ((scalar >> 12) & 0x3f));
	key[2] = (char)(0x80 | ((scalar >> 6) & 0x3f));
	key[3] = (char)(0x80 | (scalar & 0x3f));
	key[4] = '\0';
    }
    return 1;
}

int
bu_binding_key_utf16(unsigned int *pending_high, unsigned int unit, char key[BU_BINDING_KEY_CAPACITY])
{
    using namespace bu_binding_detail;
    if (!pending_high || !key)
	return 0;
    unsigned int high = *pending_high;
    *pending_high = 0;
    if (unit >= binding_utf16_high_first && unit < binding_utf16_low_first) {
	*pending_high = unit;
	return 0;
    }
    if (unit >= binding_utf16_low_first && unit <= binding_utf16_surrogate_last) {
	if (high < binding_utf16_high_first || high >= binding_utf16_low_first)
	    return 0;
	return bu_binding_key_utf8(binding_utf16_pair_base + ((high - binding_utf16_high_first) << binding_utf16_payload_bits) +
	    unit - binding_utf16_low_first, key);
    }
    return unit <= 0xffff ? bu_binding_key_utf8(unit, key) : 0;
}

struct bu_binding_set {
    std::mutex mutex;
    bu_binding_detail::binding_catalogs catalogs;
    std::array<bu_binding_detail::binding_contexts, BU_BINDING_USER + 1> layers;
};

struct bu_binding_set *
bu_binding_create(void)
{
    try {
	return new bu_binding_set;
    } catch (const std::exception &error) {
	bu_log("bu_binding_create: %s\n", error.what());
	return nullptr;
    }
}

void
bu_binding_free(struct bu_binding_set *bindings)
{
    delete bindings;
}

int
bu_binding_set_schema(struct bu_binding_set *bindings, const char *context, const char *path)
{
    if (!bindings || !context || !context[0])
	return -1;
    try {
	const auto document = bu_binding_detail::read_binding_document(path);
	bu_binding_detail::require_binding(document.is_object() && document.contains("actions") && document["actions"].is_object(),
	    "catalog needs an actions object");
	std::set<std::string> actions;
	for (const auto &action : document["actions"].items()) {
	    bu_binding_detail::require_binding(!action.key().empty() && action.value().is_string(), "invalid action catalog entry");
	    actions.insert(action.key());
	}
	std::lock_guard<std::mutex> lock(bindings->mutex);
	for (const auto &layer : bindings->layers)
	    bu_binding_detail::require_binding(layer.find(context) == layer.end(), "load catalogs before installing context bindings");
	bindings->catalogs[context] = std::move(actions);
	return 0;
    } catch (const std::exception &error) {
	bu_log("bu_binding_set_schema: %s\n", error.what());
	return -1;
    }
}

static int
install_binding_document(struct bu_binding_set *bindings, const bu_binding_detail::binding_json &document, enum bu_binding_layer layer)
{
    std::lock_guard<std::mutex> lock(bindings->mutex);
    auto contexts = bu_binding_detail::parse_binding_document(document, bindings->catalogs);
    bindings->layers[layer].swap(contexts);
    return 0;
}

int
bu_binding_load(struct bu_binding_set *bindings, const char *path, enum bu_binding_layer layer)
{
    if (!bindings || (layer != BU_BINDING_DEFAULTS && layer != BU_BINDING_USER))
	return -1;
    try {
	return install_binding_document(bindings, bu_binding_detail::read_binding_document(path), layer);
    } catch (const std::exception &error) {
	bu_log("bu_binding_load: %s\n", error.what());
	return -1;
    }
}

int
bu_binding_load_str(struct bu_binding_set *bindings, const char *document, enum bu_binding_layer layer)
{
    if (!bindings || !document || (layer != BU_BINDING_DEFAULTS && layer != BU_BINDING_USER))
	return -1;
    try {
	return install_binding_document(bindings, bu_binding_detail::binding_json::parse(document), layer);
    } catch (const std::exception &error) {
	bu_log("bu_binding_load_str: %s\n", error.what());
	return -1;
    }
}

int
bu_binding_process_event(struct bu_binding_set *bindings, const char *context, const struct bu_binding_event *event,
    const struct bu_binding_action *actions, void *event_data)
{
    if (!bindings || !context || !context[0] || !event || !actions || event->type <= BU_BINDING_EVENT_NONE ||
	event->type > BU_BINDING_MOUSE_WHEEL || (event->modifiers & ~bu_binding_detail::binding_modifiers) ||
	event->button < BU_BINDING_NO_BUTTON || event->button > BU_BINDING_BUTTON_FORWARD || !std::isfinite(event->wheel))
	return -1;
    try {
	std::string action;
	{
	    std::lock_guard<std::mutex> lock(bindings->mutex);
	    const bu_binding_detail::binding_rule *rule = bu_binding_detail::match_binding(bindings->layers[BU_BINDING_USER], context, *event);
	    if (!rule)
		rule = bu_binding_detail::match_binding(bindings->layers[BU_BINDING_DEFAULTS], context, *event);
	    if (!rule)
		return 0;
	    action = rule->action;
	}
	if (action.empty())
	    return 0;
	for (const struct bu_binding_action *handler = actions; handler->name; ++handler) {
	    if (handler->func && action == handler->name)
		return handler->func(event, handler->data, event_data);
	}
	return 0;
    } catch (const std::exception &error) {
	bu_log("bu_binding_process_event: %s\n", error.what());
	return -1;
    } catch (...) {
	bu_log("bu_binding_process_event: action threw an unknown exception\n");
	return -1;
    }
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
