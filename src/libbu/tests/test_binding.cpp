/*                 T E S T _ B I N D I N G . C P P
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

#include <memory>
#include <stdexcept>
#include <string>

#include "bu/app.h"
#include "bu/binding.h"
#include "bu/log.h"

namespace binding_test {

static void
check(bool valid, const char *message)
{
    if (!valid)
	throw std::runtime_error(message);
}

struct capture {
    int calls = 0;
    int handler = 0;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
};

static int
record(const struct bu_binding_event *event, const void *registered_data, void *event_data)
{
    auto *result = static_cast<capture *>(event_data);
    ++result->calls;
    result->handler = *static_cast<const int *>(registered_data);
    result->event = *event;
    return 1;
}

static int
decline(const struct bu_binding_event *, const void *, void *)
{
    return 0;
}

static int
fail(const struct bu_binding_event *, const void *, void *)
{
    return -1;
}

static int
throw_error(const struct bu_binding_event *, const void *, void *)
{
    throw std::runtime_error("test action failure");
}

static int
reload(const struct bu_binding_event *, const void *configuration, void *)
{
    auto *bindings = const_cast<struct bu_binding_set *>(static_cast<const struct bu_binding_set *>(configuration));
    return bu_binding_load_str(bindings, R"({"contexts":{}})", BU_BINDING_USER) == 0 ? 1 : -1;
}

using owned_bindings = std::unique_ptr<struct bu_binding_set, decltype(&bu_binding_free)>;

static void
test_key_encoding()
{
    char key[BU_BINDING_KEY_CAPACITY];
    unsigned int pending = 0;
    check(bu_binding_key_utf8('a', key) == 1 && std::string(key) == "A", "ASCII normalization failed");
    check(bu_binding_key_utf8('"', key) == 1 && std::string(key) == "\"", "punctuation encoding failed");
    check(bu_binding_key_utf8(0xe9, key) == 1 && std::string(key) == "\xc3\xa9", "Latin-1 key encoding failed");
    check(bu_binding_key_utf16(&pending, 0xd83d, key) == 0 &&
	bu_binding_key_utf16(&pending, 0xde00, key) == 1 && std::string(key) == "\xf0\x9f\x98\x80" && !pending,
	"supplementary Unicode key encoding failed");
    check(bu_binding_key_utf16(&pending, 0xde00, key) == 0, "unpaired low surrogate accepted");
    check(bu_binding_key_utf16(&pending, 0xd83d, key) == 0 &&
	bu_binding_key_utf16(&pending, 'r', key) == 1 && std::string(key) == "R" && !pending,
	"interrupted surrogate pair corrupted the next key");
    check(bu_binding_key_utf8(0x110000, key) == 0 && bu_binding_key_utf8(0xd800, key) == 0 &&
	bu_binding_key_utf8('\n', key) == 0 && bu_binding_key_utf8(0x85, key) == 0, "invalid/control scalar accepted");
}

static void
run(const char *fixture, const char *catalog)
{
    owned_bindings bindings(bu_binding_create(), bu_binding_free);
    check(bindings != nullptr, "configuration creation failed");
    auto *set = bindings.get();
    int first = 1;
    int second = 2;
    int specific = 3;
    const struct bu_binding_action actions[] = {
	{"fb_close_window", record, &first},
	{"general", record, &first},
	{"specific", record, &specific},
	{"other", record, &second},
	{"decline", decline, nullptr},
	{"fail", fail, nullptr},
	{"throw", throw_error, nullptr},
	{"reload", reload, set},
	{nullptr, nullptr, nullptr}
    };
    const struct bu_binding_action other_target[] = {
	{"fb_close_window", record, &second},
	{nullptr, nullptr, nullptr}
    };
    const struct bu_binding_action missing[] = {{nullptr, nullptr, nullptr}};
    capture target;
    struct bu_binding_event event = BU_BINDING_EVENT_INIT;
    event.type = BU_BINDING_MOUSE_PRESS;
    event.button = BU_BINDING_BUTTON_RIGHT;
    event.x = 37;
    event.y = 91;
    check(bu_binding_set_schema(set, "fb", catalog) == 0, "catalog load failed");
    check(bu_binding_load(set, fixture, BU_BINDING_DEFAULTS) == 0, "fixture load failed");
    check(bu_binding_process_event(set, "fb", &event, actions, &target) == 1 && target.handler == first,
	"matching default did not dispatch");
    check(target.event.x == event.x && target.event.y == event.y, "event data was not preserved");
    check(bu_binding_process_event(set, "fb", &event, other_target, &target) == 1 && target.handler == second,
	"target handler tables interfered");
    check(bu_binding_process_event(set, "fb", &event, missing, &target) == 0,
	"missing callback consumed an event");
    check(bu_binding_load_str(set, R"({"contexts":{"fb":{"bindings":[{"match":{"type":"mouse-press"},"action":"unknown"}]}}})", BU_BINDING_USER) < 0,
	"unknown catalog action was accepted");
    check(bu_binding_set_schema(set, "fb", catalog) < 0, "installed catalog changed underneath bindings");
    check(bu_binding_load_str(set, R"({"contexts":{"fb":{"bindings":[{"match":{"type":"mouse-press","button":2},"action":null}]}}})", BU_BINDING_USER) == 0,
	"unbinding load failed");
    check(bu_binding_process_event(set, "fb", &event, actions, &target) == 0, "unbinding fell through to defaults");
    check(bu_binding_load(set, fixture, BU_BINDING_DEFAULTS) == 0 &&
	bu_binding_process_event(set, "fb", &event, actions, &target) == 0,
	"reloading defaults overwrote user layer");
    check(bu_binding_load_str(set, R"({"contexts":{}})", BU_BINDING_USER) == 0 &&
	bu_binding_process_event(set, "fb", &event, actions, &target) == 1, "clearing overrides did not restore defaults");

    const char *overlap = R"({"version":1,"contexts":{"test":{"bindings":[
	{"match":{"type":"key-press","key":"R"},"action":"general"},
	{"match":{"type":"key-press","key":"R","modifiers":["Shift"]},"action":"specific"},
	{"match":{"type":"key-press","key":"R","modifiers":["Shift"]},"action":"other"},
	{"match":{"type":"mouse-move","button":0},"action":"general"},
	{"match":{"type":"mouse-move","button":0,"modifiers":["Control"]},"action":"specific"},
	{"match":{"type":"key-press","key":"Q","modifiers":[]},"action":"general"}
    ]}}})";
    check(bu_binding_load_str(set, overlap, BU_BINDING_DEFAULTS) == 0, "overlap fixture failed");
    event.type = BU_BINDING_KEY_PRESS;
    event.key = "R";
    event.button = BU_BINDING_NO_BUTTON;
    event.modifiers = BU_BINDING_MOD_SHIFT;
    check(bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == specific,
	"specific key binding or file-order tie failed");
    event.modifiers |= BU_BINDING_MOD_CONTROL;
    check(bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == first,
	"explicit modifier set matched extra modifiers");
    event.type = BU_BINDING_MOUSE_MOVE;
    event.key = nullptr;
    event.button = BU_BINDING_BUTTON_LEFT;
    event.modifiers = BU_BINDING_MOD_CONTROL;
    check(bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == specific,
	"generic drag shadowed specific drag");
    event.type = BU_BINDING_KEY_PRESS;
    event.key = "Q";
    event.button = BU_BINDING_NO_BUTTON;
    check(bu_binding_process_event(set, "test", &event, actions, &target) == 0,
	"explicit empty modifiers matched modified key");
    event.modifiers = BU_BINDING_MOD_NONE;
    check(bu_binding_process_event(set, "test", &event, actions, &target) == 1, "unmodified key failed");

    const char *user = R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press"},"action":"other"}]}}})";
    check(bu_binding_load_str(set, user, BU_BINDING_USER) == 0 &&
	bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == second,
	"user layer did not precede defaults");
    const char *invalid[] = {
	"{", "[]", R"({"version":2,"contexts":{}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press"},"action":"general"},{"match":{},"action":17}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press"},"action":17}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":[],"action":"general"}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"unknown"},"action":"general"}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press","button":0},"action":"general"}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"mouse-press","button":99},"action":"general"}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press","modifiers":["Unknown"]},"action":"general"}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press","modifiers":["Shift","Shift"]},"action":"general"}]}}})",
	R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press","typo":1},"action":"general"}]}}})"
    };
    for (const char *document : invalid) {
	check(bu_binding_load_str(set, document, BU_BINDING_USER) < 0, "malformed document was accepted");
	check(bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == second,
	    "failed replacement modified live bindings");
    }
    check(bu_binding_load_str(set, R"({"contexts":{}})", BU_BINDING_USER) == 0 &&
	bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == first,
	"replaced user layer retained stale rules");
    for (const char *action : {"decline", "fail", "throw"}) {
	std::string document = std::string(R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press"},"action":")") + action + R"("}]}}})";
	check(bu_binding_load_str(set, document.c_str(), BU_BINDING_USER) == 0, "handler fixture failed");
	int result = bu_binding_process_event(set, "test", &event, actions, &target);
	check(std::string(action) == "decline" ? result == 0 : result < 0, "handler result or exception escaped dispatch");
    }
    check(bu_binding_load_str(set, R"({"contexts":{"test":{"bindings":[{"match":{"type":"key-press"},"action":"reload"}]}}})", BU_BINDING_USER) == 0 &&
	bu_binding_process_event(set, "test", &event, actions, &target) == 1 &&
	bu_binding_process_event(set, "test", &event, actions, &target) == 1 && target.handler == first,
	"callback could not replace configuration during dispatch");
    check(bu_binding_process_event(nullptr, "test", &event, actions, &target) < 0, "null configuration accepted");
    event.button = BU_BINDING_BUTTON_FORWARD + 1;
    check(bu_binding_process_event(set, "test", &event, actions, &target) < 0, "invalid event accepted");

    owned_bindings isolated(bu_binding_create(), bu_binding_free);
    check(bu_binding_process_event(isolated.get(), "test", &event, actions, &target) < 0, "invalid isolated event accepted");
    event.button = BU_BINDING_NO_BUTTON;
    check(bu_binding_process_event(isolated.get(), "test", &event, actions, &target) == 0, "configurations leaked into each other");
}

} // namespace binding_test

int
main(int argc, char *argv[])
{
    bu_setprogname(argv[0]);
    if (argc != 3) {
	bu_log("Usage: %s bindings.json action_catalog.json\n", argv[0]);
	return 1;
    }
    try {
	binding_test::test_key_encoding();
	binding_test::run(argv[1], argv[2]);
	return 0;
    } catch (const std::exception &error) {
	bu_log("binding regression: %s\n", error.what());
	return 1;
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
