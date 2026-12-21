/*                    T E S T _ E V E N T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "bu/app.h"
#include "bu/file.h"
#include "bv/lod.h"
#include "ged.h"
#include "ged/database.h"
#include "ged/db_index.h"
#include "ged/scene.h"

static int failures = 0;

#define CHECK(expression, message) do { \
    if (!(expression)) { \
	bu_log("FAIL: %s\n", (message)); \
	failures++; \
    } \
} while (0)

struct observation {
    std::vector<std::string> calls;
    std::vector<std::string> names;
    std::vector<std::string> new_names;
    std::vector<enum ged_event_kind> kinds;
    ged_event_observer_token self = 0;
    ged_event_observer_token other = 0;
    bool publish_followup = false;
};

static void
record_events(struct ged *UNUSED(gedp), const struct ged_event *events,
	      size_t event_count, const struct ged_event_result *result,
	      void *client_data)
{
    observation *state = static_cast<observation *>(client_data);
    state->calls.push_back("record");
    CHECK(ged_event_result_coalesced_count(result) == event_count,
	"observer result describes delivered events");
    for (size_t i = 0; i < event_count; i++) {
	state->names.push_back(events[i].name ? events[i].name : "");
	state->new_names.push_back(events[i].new_name ? events[i].new_name : "");
	state->kinds.push_back(events[i].kind);
    }
}

static bool
observed_rename(const observation &state, const char *old_name,
	const char *new_name)
{
    for (size_t i = 0; i < state.kinds.size(); i++) {
	if (state.kinds[i] == GED_EVENT_OBJECT_RENAMED &&
		state.names[i] == old_name && state.new_names[i] == new_name)
	    return true;
    }
    return false;
}

static void
record_internal(struct ged *UNUSED(gedp),
		const struct ged_event *UNUSED(events),
		size_t UNUSED(event_count),
		const struct ged_event_result *UNUSED(result),
		void *client_data)
{
    observation *state = static_cast<observation *>(client_data);
    state->calls.push_back("internal");
}

static void
record_post(struct ged *UNUSED(gedp),
	    const struct ged_event *UNUSED(events),
	    size_t UNUSED(event_count),
	    const struct ged_event_result *UNUSED(result),
	    void *client_data)
{
    observation *state = static_cast<observation *>(client_data);
    state->calls.push_back("post");
}

static void
remove_observers(struct ged *gedp,
		 const struct ged_event *UNUSED(events),
		 size_t UNUSED(event_count),
		 const struct ged_event_result *UNUSED(result),
		 void *client_data)
{
    observation *state = static_cast<observation *>(client_data);
    state->calls.push_back("remove");
    CHECK(ged_event_observer_remove(gedp, state->self) == 1,
	"observer removes itself during dispatch");
    CHECK(ged_event_observer_remove(gedp, state->other) == 1,
	"observer removes a later observer during dispatch");
}

static void
publish_followup(struct ged *gedp, const struct ged_event *events,
		 size_t event_count,
		 const struct ged_event_result *UNUSED(result),
		 void *client_data)
{
    observation *state = static_cast<observation *>(client_data);
    state->calls.push_back(events[0].name ? events[0].name : "");
    if (!state->publish_followup || event_count != 1 ||
	!events[0].name || !BU_STR_EQUAL(events[0].name, "first"))
	return;
    state->publish_followup = false;
    struct ged_event event;
    ged_event_init(&event);
    event.kind = GED_EVENT_OBJECT_MODIFIED;
    event.name = "second";
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"reentrant publication is accepted");
}

static void
publish_in_batch(struct ged *gedp, const struct ged_event *events,
	size_t count, const struct ged_event_result *UNUSED(result),
	void *UNUSED(client_data))
{
    if (count != 1 || !BU_STR_EQUAL(events[0].name, "start"))
	return;

    CHECK(ged_event_batch_begin(gedp) == GED_EVENT_OK,
	"event observer can open a batch");
    struct ged_event event = {};
    event.kind = GED_EVENT_OBJECT_MODIFIED;
    event.name = "batched";
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"observer can publish into an open batch");
}


static void
test_reentrant_batch(struct ged *gedp)
{
    observation state;
    const auto publisher = ged_event_observer_add(gedp, GED_EVENT_OBSERVER_INTERNAL,
	publish_in_batch, nullptr);
    const auto recorder = ged_event_observer_add(gedp, GED_EVENT_OBSERVER_POST_RECONCILE,
	record_events, &state);

    struct ged_event event = {};
    event.kind = GED_EVENT_OBJECT_MODIFIED;
    event.name = "start";
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK &&
	state.names.size() == 1 && state.names.front() == "start",
	"a batch opened during dispatch defers its events");
    CHECK(ged_event_batch_end(gedp, nullptr) == GED_EVENT_OK &&
	state.names.size() == 2 && state.names.back() == "batched",
	"deferred events dispatch when the outer batch closes");

    ged_event_observer_remove(gedp, recorder);
    ged_event_observer_remove(gedp, publisher);
}


struct dispatch_state {
    int calls = 0;
    bool work_ran = false;
};

static int
owner_dispatch(struct ged *UNUSED(gedp), ged_event_work_func_t work,
	       void *work_data, void *client_data)
{
    dispatch_state *state = static_cast<dispatch_state *>(client_data);
    state->calls++;
    work(work_data);
    state->work_ran = true;
    return 0;
}

static int
incomplete_dispatch(struct ged *UNUSED(gedp),
		    ged_event_work_func_t UNUSED(work),
		    void *UNUSED(work_data), void *UNUSED(client_data))
{
    return 0;
}

static void
test_batching_and_payloads(struct ged *gedp)
{
    observation state;
    ged_event_observer_token observer = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_POST_RECONCILE, record_events, &state);
    CHECK(observer != 0, "post-reconcile observer is registered");

    struct ged_event_result *result = ged_event_result_create();
    char copied_name[] = "alpha";
    struct ged_event events[3];
    for (size_t i = 0; i < 3; i++)
	ged_event_init(&events[i]);
    events[0].kind = GED_EVENT_OBJECT_MODIFIED;
    events[0].name = copied_name;
    events[1] = events[0];
    events[2].kind = GED_EVENT_COMB_INSTANCE_REMOVED;
    events[2].parent_name = "comb";
    events[2].child_name = "alpha";
    events[2].path = "comb/alpha";

    CHECK(ged_event_batch_begin(gedp) == GED_EVENT_OK,
	"outer batch begins");
    CHECK(ged_event_batch_begin(gedp) == GED_EVENT_OK,
	"nested batch begins");
    CHECK(ged_event_publish(gedp, events, 3, result) == GED_EVENT_OK,
	"batched events are accepted");
    bu_strlcpy(copied_name, "other", sizeof(copied_name));
    CHECK(state.calls.empty(), "nested batch does not dispatch early");
    CHECK(ged_event_batch_end(gedp, result) == GED_EVENT_OK,
	"nested batch ends");
    CHECK(state.calls.empty(), "inner batch end does not dispatch");
    CHECK(ged_event_batch_end(gedp, result) == GED_EVENT_OK,
	"outer batch ends");

    CHECK(state.calls.size() == 1, "batch dispatches once");
    CHECK(state.names.size() == 2 && state.names[0] == "alpha",
	"publisher payloads are copied before dispatch");
    CHECK(ged_event_result_event_count(result) == 3,
	"result records valid input count");
    CHECK(ged_event_result_coalesced_count(result) == 2,
	"exact duplicate events are coalesced");
    CHECK(ged_event_result_name_count(result) == 2,
	"result collects unique affected names");
    CHECK(ged_event_result_path_count(result) == 1 &&
	BU_STR_EQUAL(ged_event_result_path_at(result, 0), "comb/alpha"),
	"result reports affected paths");

    CHECK(ged_event_observer_remove(gedp, observer) == 1,
	"observer is removed");
    ged_event_result_destroy(result);
}

static void
test_phase_order_and_removal(struct ged *gedp)
{
    observation phases;
    ged_event_observer_token internal = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_INTERNAL, record_internal, &phases);
    ged_event_observer_token post = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_POST_RECONCILE, record_post, &phases);

    struct ged_event event;
    ged_event_init(&event);
    event.kind = GED_EVENT_OBJECT_ADDED;
    event.name = "ordered";
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"ordered event publishes");
    CHECK(phases.calls.size() == 2 && phases.calls[0] == "internal" &&
	phases.calls[1] == "post", "internal observers precede post observers");
    ged_event_observer_remove(gedp, internal);
    ged_event_observer_remove(gedp, post);

    observation removal;
    removal.self = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_INTERNAL, remove_observers, &removal);
    removal.other = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_INTERNAL, record_internal, &removal);
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"removal event publishes");
    CHECK(removal.calls.size() == 1 && removal.calls[0] == "remove",
	"removed later observer is skipped in current dispatch");
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"event publishes after observer removal");
    CHECK(removal.calls.size() == 1,
	"self-removed observer does not run again");
}

static void
test_reentrancy_and_owner_dispatch(struct ged *gedp)
{
    observation reentrant;
    reentrant.publish_followup = true;
    ged_event_observer_token observer = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_POST_RECONCILE, publish_followup, &reentrant);
    struct ged_event event;
    ged_event_init(&event);
    event.kind = GED_EVENT_OBJECT_MODIFIED;
    event.name = "first";
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"initial reentrant event publishes");
    CHECK(reentrant.calls.size() == 2 && reentrant.calls[0] == "first" &&
	reentrant.calls[1] == "second",
	"reentrant event is deferred until current dispatch completes");
    ged_event_observer_remove(gedp, observer);

    dispatch_state dispatch;
    CHECK(ged_event_dispatch_set(gedp, owner_dispatch, &dispatch) ==
	GED_EVENT_OK, "owner dispatcher is installed");
    CHECK(ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK,
	"owner-dispatched event publishes");
    CHECK(dispatch.calls == 1 && dispatch.work_ran,
	"event work uses the synchronous owner dispatcher");
    CHECK(ged_event_dispatch_set(gedp, nullptr, nullptr) == GED_EVENT_OK,
	"owner dispatcher is cleared");

    struct ged_event_result *result = ged_event_result_create();
    CHECK(ged_event_dispatch_set(gedp, incomplete_dispatch, nullptr) ==
	GED_EVENT_OK, "incomplete dispatcher is installed");
    CHECK(ged_event_publish(gedp, &event, 1, result) == GED_EVENT_ERROR,
	"dispatcher must complete work before returning");
    CHECK(ged_event_result_status(result) == GED_EVENT_ERROR &&
	std::strlen(ged_event_result_diagnostic(result)) > 0,
	"dispatcher failure records a diagnostic");
    CHECK(ged_event_dispatch_set(gedp, nullptr, nullptr) == GED_EVENT_OK,
	"incomplete dispatcher is cleared");
    ged_event_result_destroy(result);
}

static void
check_directory_removal(struct ged *gedp,
    const struct ged_event *events, size_t event_count,
    const struct ged_event_result *result, void *client_data)
{
    record_events(gedp, events, event_count, result, client_data);
    for (size_t i = 0; i < event_count; i++) {
	if (events[i].kind == GED_EVENT_OBJECT_REMOVED)
	    CHECK(db_lookup(gedp->dbip, events[i].name, LOOKUP_QUIET) == RT_DIR_NULL,
		"removal observers see the unlinked directory entry");
    }
}


static void
test_librt_bridge(void)
{
    struct db_i *dbip = db_open_inmem();
    CHECK(dbip != DBI_NULL, "in-memory database opens");
    if (dbip == DBI_NULL)
	return;

    struct bu_vls address = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&address, "%p", (void *)dbip);
    struct ged *gedp = ged_open("inmem", bu_vls_cstr(&address), 0);
    bu_vls_free(&address);
    CHECK(gedp != GED_NULL, "GED context adopts in-memory database");
    if (gedp == GED_NULL) {
	db_close(dbip);
	return;
    }

    CHECK(ged_scene_initialize(gedp), "semantic scene state initializes");

    observation state;
    ged_event_observer_token observer = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_POST_RECONCILE, check_directory_removal, &state);
    int type = ID_SPH;
    struct directory *dp = db_diradd(gedp->dbip, "direct.s",
	RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, &type);
    CHECK(dp != RT_DIR_NULL, "direct librt directory addition succeeds");
    CHECK(state.kinds.size() == 1 &&
	state.kinds[0] == GED_EVENT_OBJECT_ADDED &&
	state.names[0] == "direct.s",
	"direct librt addition publishes a GED event");
    struct ged_db_change_set *added_changes =
	ged_db_change_set_create(gedp, 0);
    const uint64_t added_revision =
	ged_db_change_set_revision(added_changes);

    if (dp != RT_DIR_NULL)
	CHECK(db_dirdelete(gedp->dbip, dp) == 0,
	    "direct librt directory removal succeeds");
    CHECK(state.kinds.size() == 2 &&
	state.kinds[1] == GED_EVENT_OBJECT_REMOVED &&
	state.names[1] == "direct.s",
	"direct librt removal publishes a GED event");

    struct ged_db_change_set *public_changes =
	ged_db_change_set_create(gedp, 0);
    CHECK(public_changes != nullptr &&
	ged_db_change_set_revision(public_changes) != 0 &&
	ged_db_change_set_object_count(public_changes,
	    GED_DB_CHANGE_OBJECT_ADDED) == 1 &&
	ged_db_change_set_object_count(public_changes,
	    GED_DB_CHANGE_OBJECT_REMOVED) == 1 &&
	BU_STR_EQUAL(ged_db_change_set_object_at(public_changes,
	    GED_DB_CHANGE_OBJECT_ADDED, 0), "direct.s") &&
	BU_STR_EQUAL(ged_db_change_set_object_at(public_changes,
	    GED_DB_CHANGE_OBJECT_REMOVED, 0), "direct.s"),
	"public change set owns classified direct librt changes");
    const uint64_t public_revision =
	ged_db_change_set_revision(public_changes);
    struct ged_db_change_set *later_changes =
	ged_db_change_set_create(gedp, public_revision);
    CHECK(later_changes != nullptr &&
	ged_db_change_set_revision(later_changes) == 0,
	"public change sets filter already observed revisions");
    ged_db_change_set_destroy(later_changes);
    ged_db_change_set_destroy(public_changes);

    CHECK(added_changes != nullptr && added_revision != 0 &&
	ged_db_change_set_object_count(added_changes,
	    GED_DB_CHANGE_OBJECT_ADDED) == 1,
	"change tracking retains the addition revision");
    CHECK(ged_db_change_reconcile(gedp) == GED_DB_CHANGE_EFFECT_DATABASE,
	"pending change batches reconcile explicitly");
    CHECK(ged_db_change_reconcile(gedp) == GED_DB_CHANGE_EFFECT_NONE,
	"each change revision reconciles only once");

    CHECK(ged_db_change_acknowledge(gedp, added_revision),
	"the addition revision is acknowledged");
    struct ged_db_change_set *remaining_changes =
	ged_db_change_set_create(gedp, 0);
    CHECK(remaining_changes != nullptr &&
	ged_db_change_set_object_count(remaining_changes,
	    GED_DB_CHANGE_OBJECT_ADDED) == 0 &&
	ged_db_change_set_object_count(remaining_changes,
	    GED_DB_CHANGE_OBJECT_REMOVED) == 1,
	"acknowledging one revision preserves later snapshots");
    CHECK(ged_db_change_acknowledge(gedp,
	ged_db_change_set_revision(remaining_changes)),
	"the removal revision is acknowledged");
    struct ged_db_change_set *empty_changes =
	ged_db_change_set_create(gedp, 0);
    CHECK(empty_changes != nullptr &&
	ged_db_change_set_revision(empty_changes) == 0,
	"acknowledging the latest reconciled revision clears history");
    ged_db_change_set_destroy(empty_changes);
    ged_db_change_set_destroy(remaining_changes);
    ged_db_change_set_destroy(added_changes);

    struct ged_event rebuild = {};
    rebuild.kind = GED_EVENT_BATCH_REBUILD;
    CHECK(ged_event_publish(gedp, &rebuild, 1, nullptr) == GED_EVENT_OK &&
	ged_db_change_reconcile(gedp) == GED_DB_CHANGE_EFFECT_DATABASE,
	"an inventory rebuild reconciles without individual object events");

    ged_event_observer_remove(gedp, observer);
    ged_close(gedp);
}

static void
test_dbi_change_inventory(void)
{
    struct db_i *dbip = db_open_inmem();
    CHECK(dbip != DBI_NULL, "inventory database opens");
    if (dbip == DBI_NULL)
	return;

    struct bu_vls address = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&address, "%p", (void *)dbip);
    struct ged *gedp = ged_open("inmem", bu_vls_cstr(&address), 0);
    bu_vls_free(&address);
    CHECK(gedp != GED_NULL, "inventory GED context opens");
    if (gedp == GED_NULL) {
	db_close(dbip);
	return;
    }

    CHECK(ged_scene_initialize(gedp), "inventory scene state initializes");
    gedp->ged_lod = bv_mesh_lod_context_create("event_inventory.g");
    CHECK(gedp->ged_lod != nullptr, "inventory LoD context opens");
    constexpr unsigned long long added_lod_key = 1001;
    constexpr unsigned long long changed_lod_key = 1002;
    constexpr unsigned long long removed_lod_key = 1003;
    constexpr unsigned long long renamed_lod_key = 1004;
    if (gedp->ged_lod) {
	bv_mesh_lod_key_put(gedp->ged_lod, "added.s", added_lod_key);
	bv_mesh_lod_key_put(gedp->ged_lod, "changed.s", changed_lod_key);
	bv_mesh_lod_key_put(gedp->ged_lod, "removed.s", removed_lod_key);
	bv_mesh_lod_key_put(gedp->ged_lod, "old.s", renamed_lod_key);
    }

    struct ged_event events[5];
    for (size_t i = 0; i < 5; i++)
	ged_event_init(&events[i]);
    events[0].kind = GED_EVENT_OBJECT_ADDED;
    events[0].name = "added.s";
    events[1].kind = GED_EVENT_OBJECT_MODIFIED;
    events[1].name = "changed.s";
    events[2].kind = GED_EVENT_OBJECT_REMOVED;
    events[2].name = "removed.s";
    events[3].kind = GED_EVENT_COMB_INSTANCE_REMOVED;
    events[3].parent_name = "parent.c";
    events[3].child_name = "child.s";
    events[3].path = "parent.c/child.s";
    events[4].kind = GED_EVENT_OBJECT_RENAMED;
    events[4].name = "old.s";
    events[4].new_name = "new.s";

    CHECK(ged_event_publish(gedp, events, 5, nullptr) == GED_EVENT_OK,
	"mixed mutation batch publishes");
    struct ged_db_change_set *public_changes =
	ged_db_change_set_create(gedp, 0);
    CHECK(public_changes != nullptr &&
	(ged_db_change_set_flags(public_changes) &
	    (GED_DB_CHANGE_STRUCTURAL | GED_DB_CHANGE_NREF_DIRTY)) ==
	    (GED_DB_CHANGE_STRUCTURAL | GED_DB_CHANGE_NREF_DIRTY) &&
	ged_db_change_set_rename_count(public_changes) == 1 &&
	BU_STR_EQUAL(ged_db_change_set_rename_old_at(public_changes, 0),
	    "old.s") &&
	BU_STR_EQUAL(ged_db_change_set_rename_new_at(public_changes, 0),
	    "new.s") &&
	ged_db_change_set_path_count(public_changes) == 1 &&
	BU_STR_EQUAL(ged_db_change_set_path_at(public_changes, 0),
	    "parent.c/child.s"),
	"public change set preserves flags, renames, and paths");
    const uint64_t inventory_revision =
	ged_db_change_set_revision(public_changes);
    CHECK(ged_db_change_set_object_count(public_changes,
	GED_DB_CHANGE_OBJECT_ADDED) == 1 &&
	ged_db_change_set_object_count(public_changes,
	    GED_DB_CHANGE_OBJECT_MODIFIED) == 2 &&
	ged_db_change_set_object_count(public_changes,
	    GED_DB_CHANGE_OBJECT_REMOVED) == 1,
	"change set classifies object mutations");
    CHECK(ged_db_change_acknowledge(gedp, inventory_revision),
	"acknowledgement request is accepted");
    struct ged_db_change_set *retained_changes =
	ged_db_change_set_create(gedp, 0);
    CHECK(retained_changes != nullptr &&
	ged_db_change_set_revision(retained_changes) == inventory_revision,
	"unreconciled revisions remain retained");
    ged_db_change_set_destroy(retained_changes);
    ged_db_change_set_destroy(public_changes);

    if (gedp->ged_lod) {
	CHECK(bv_mesh_lod_key_get(gedp->ged_lod, "changed.s") ==
	    changed_lod_key,
	    "recording changes does not invalidate LoD data prematurely");
    }

    ged_db_change_reconcile(gedp);
    if (gedp->ged_lod) {
	CHECK(bv_mesh_lod_key_get(gedp->ged_lod, "added.s") == 0 &&
	    bv_mesh_lod_key_get(gedp->ged_lod, "changed.s") == 0 &&
	    bv_mesh_lod_key_get(gedp->ged_lod, "removed.s") == 0 &&
	    bv_mesh_lod_key_get(gedp->ged_lod, "old.s") == 0,
	    "reconciliation invalidates LoD names for every mutation class");
    }
    ged_db_change_acknowledge(gedp, inventory_revision);
    retained_changes = ged_db_change_set_create(gedp, 0);
    CHECK(retained_changes != nullptr &&
	ged_db_change_set_revision(retained_changes) == 0,
	"reconciled inventory can be acknowledged");
    ged_db_change_set_destroy(retained_changes);

    observation followup;
    followup.publish_followup = true;
    ged_event_observer_token observer = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_INTERNAL, publish_followup, &followup);
    struct ged_event first;
    ged_event_init(&first);
    first.kind = GED_EVENT_OBJECT_MODIFIED;
    first.name = "first";
    CHECK(ged_event_publish(gedp, &first, 1, nullptr) == GED_EVENT_OK,
	"followup inventory events publish");
    struct ged_db_change_set *followup_changes =
	ged_db_change_set_create(gedp, 0);
    CHECK(followup_changes != nullptr &&
	ged_db_change_set_object_count(followup_changes,
	    GED_DB_CHANGE_OBJECT_MODIFIED) == 2,
	"changes during dispatch become a later revision");
    ged_db_change_set_destroy(followup_changes);
    ged_db_change_update(gedp);
    followup_changes = ged_db_change_set_create(gedp, 0);
    CHECK(followup_changes != nullptr &&
	ged_db_change_set_revision(followup_changes) == 0,
	"scene refresh consumes reconciled snapshot history");
    ged_db_change_set_destroy(followup_changes);
    ged_event_observer_remove(gedp, observer);

    ged_close(gedp);
}

static void
test_dbi_duplicate_instances(void)
{
    struct db_i *dbip = db_open_inmem();
    CHECK(dbip != DBI_NULL, "duplicate instance database opens");
    if (dbip == DBI_NULL)
	return;

    struct bu_vls address = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&address, "%p", (void *)dbip);
    struct ged *gedp = ged_open("inmem", bu_vls_cstr(&address), 0);
    bu_vls_free(&address);
    CHECK(gedp != GED_NULL, "duplicate instance GED context opens");
    if (gedp == GED_NULL) {
	db_close(dbip);
	return;
    }

    CHECK(ged_scene_initialize(gedp),
	"duplicate instance scene state initializes");
    const char *make_args[] = {"make", "duplicate.s", "sph"};
    CHECK(ged_exec(gedp, 3, make_args) == BRLCAD_OK,
	"duplicate instance solid is created");
    const char *group_args[] = {
	"g", "duplicate.g", "duplicate.s", "duplicate.s"
    };
    CHECK(ged_exec(gedp, 4, group_args) == BRLCAD_OK,
	"combination with duplicate members is created");
    ged_db_change_reconcile(gedp);
    ged_db_index_refresh(gedp);

    ged_db_index_id group_id = 0;
    CHECK(ged_db_index_path_resolve(gedp, "duplicate.g", &group_id, 1) == 1,
	"duplicate combination resolves in the database index");
    const size_t child_count = ged_db_index_child_count(gedp, group_id);
    CHECK(child_count == 2,
	"database index records both duplicate members");
    size_t instance_count = 0;
    for (size_t i = 0; i < child_count; i++) {
	struct ged_db_index_child child = {};
	CHECK(ged_db_index_child_at(gedp, group_id, i, &child) &&
	    ged_db_index_valid_id(gedp, child.record.id),
	    "duplicate member identifier remains resolvable");
	if (child.record.is_instance)
	    instance_count++;
    }
    CHECK(instance_count == 1,
	"duplicate instance metadata survives index reconciliation");

    ged_close(gedp);
}

static void
test_move_all_events(void)
{
    struct db_i *dbip = db_open_inmem();
    CHECK(dbip != DBI_NULL, "move_all event database opens");
    if (dbip == DBI_NULL)
	return;

    struct bu_vls address = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&address, "%p", (void *)dbip);
    struct ged *gedp = ged_open("inmem", bu_vls_cstr(&address), 0);
    bu_vls_free(&address);
    CHECK(gedp != GED_NULL, "move_all event GED context opens");
    if (gedp == GED_NULL) {
	db_close(dbip);
	return;
    }

    const char *direct_old = "move_all_direct_old.s";
    const char *direct_new = "move_all_direct_new.s";
    const char *make_direct[] = {"make", direct_old, "sph"};
    CHECK(ged_exec(gedp, 3, make_direct) == BRLCAD_OK,
	"move_all direct source is created");

    observation direct;
    ged_event_observer_token direct_observer = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_POST_RECONCILE, record_events, &direct);
    CHECK(direct_observer != 0, "move_all direct observer registers");
    const char *move_direct[] = {"move_all", direct_old, direct_new};
    CHECK(ged_exec(gedp, 3, move_direct) == BRLCAD_OK,
	"move_all direct rename succeeds");
    CHECK(direct.calls.size() == 1,
	"move_all direct rename dispatches one event batch");
    CHECK(observed_rename(direct, direct_old, direct_new),
	"move_all direct rename publishes old and new identities");
    CHECK(db_lookup(gedp->dbip, direct_new, LOOKUP_QUIET) != RT_DIR_NULL,
	"move_all direct rename updates the database directory");
    CHECK(ged_event_observer_remove(gedp, direct_observer) == 1,
	"move_all direct observer is removed");

    const char *file_old_a = "move_all_file_old_a.s";
    const char *file_old_b = "move_all_file_old_b.s";
    const char *file_new_a = "move_all_file_new_a.s";
    const char *file_new_b = "move_all_file_new_b.s";
    const char *make_file_a[] = {"make", file_old_a, "sph"};
    const char *make_file_b[] = {"make", file_old_b, "sph"};
    CHECK(ged_exec(gedp, 3, make_file_a) == BRLCAD_OK &&
	ged_exec(gedp, 3, make_file_b) == BRLCAD_OK,
	"move_all file sources are created");

    char mapping_path[MAXPATHLEN] = {0};
    FILE *mapping = bu_temp_file(mapping_path, MAXPATHLEN);
    CHECK(mapping != NULL, "move_all mapping file is created");
    if (mapping) {
	std::fprintf(mapping, "%s %s\n", file_old_a, file_new_a);
	std::fprintf(mapping, "%s %s\n", file_old_b, file_new_b);
	std::fclose(mapping);

	observation grouped;
	ged_event_observer_token grouped_observer = ged_event_observer_add(gedp,
	    GED_EVENT_OBSERVER_POST_RECONCILE, record_events, &grouped);
	CHECK(grouped_observer != 0, "move_all file observer registers");
	const char *move_file[] = {"move_all", "-f", mapping_path};
	CHECK(ged_exec(gedp, 3, move_file) == BRLCAD_OK,
	    "move_all file renames succeed");
	CHECK(grouped.calls.size() == 1,
	    "move_all file renames dispatch one event batch");
	CHECK(observed_rename(grouped, file_old_a, file_new_a) &&
	    observed_rename(grouped, file_old_b, file_new_b),
	    "move_all file batch publishes both rename identities");
	CHECK(ged_event_observer_remove(gedp, grouped_observer) == 1,
	    "move_all file observer is removed");
	(void)bu_file_delete(mapping_path);
    }

    ged_close(gedp);
}

static void
test_concurrent_publication(struct ged *gedp)
{
    constexpr size_t thread_count = 4;
    static constexpr size_t events_per_thread = 25;
    std::atomic<size_t> publish_failures(0);
    observation state;
    ged_event_observer_token observer = ged_event_observer_add(gedp,
	GED_EVENT_OBSERVER_POST_RECONCILE, record_events, &state);

    std::vector<std::thread> publishers;
    for (size_t thread_index = 0; thread_index < thread_count;
	 thread_index++) {
	publishers.emplace_back([gedp, thread_index, &publish_failures]() {
	    for (size_t event_index = 0; event_index < events_per_thread;
		 event_index++) {
		std::string name = "parallel_" +
		    std::to_string(thread_index) + "_" +
		    std::to_string(event_index);
		struct ged_event event;
		ged_event_init(&event);
		event.kind = GED_EVENT_OBJECT_MODIFIED;
		event.name = name.c_str();
		if (ged_event_publish(gedp, &event, 1, nullptr) != GED_EVENT_OK)
		    publish_failures++;
	    }
	});
    }
    for (std::thread &publisher : publishers)
	publisher.join();

    CHECK(publish_failures == 0, "concurrent events publish successfully");
    CHECK(state.kinds.size() == thread_count * events_per_thread,
	"concurrent publications are serialized without loss");
    ged_event_observer_remove(gedp, observer);
}

struct exec_owner_observation {
    std::thread::id owner;
    bool skip = false;
    bool cancel = true;
    int pre = 0;
    int post = 0;
    int deliveries = 0;
};

static int
command_owner_dispatch(void *data, ged_exec_owner_task_t task, void *task_data)
{
    auto *state = static_cast<exec_owner_observation *>(data);
    if (state->skip)
	return BRLCAD_OK;
    if (state->owner == std::this_thread::get_id())
	return task(task_data);
    int status = BRLCAD_ERROR;
    std::thread owner([&]() {
	state->owner = std::this_thread::get_id();
	status = task(task_data);
    });
    owner.join();
    state->owner = {};
    return status;
}

static int
owner_pre_command(int UNUSED(argc), const char **UNUSED(argv), void *context,
	void *data)
{
    auto *gedp = static_cast<struct ged *>(context);
    auto *state = static_cast<exec_owner_observation *>(data);
    ++state->pre;
    CHECK(state->owner == std::this_thread::get_id() && ged_exec_active(gedp),
	"pre-callback runs on the active command owner");
    CHECK(!ged_exec_cancel_requested(gedp), "a new command does not inherit cancellation");
    if (state->cancel)
	CHECK(ged_exec_cancel_request(gedp), "the active command accepts cancellation");

    struct ged_event event;
    ged_event_init(&event);
    event.kind = GED_EVENT_OBJECT_MODIFIED;
    event.name = "owner.s";
    return ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK ?
	BRLCAD_OK : BRLCAD_ERROR;
}

static int
owner_post_command(int UNUSED(argc), const char **UNUSED(argv), void *context,
	void *data)
{
    auto *gedp = static_cast<struct ged *>(context);
    auto *state = static_cast<exec_owner_observation *>(data);
    ++state->post;
    CHECK(state->owner == std::this_thread::get_id() && ged_exec_active(gedp),
	"post-callback runs on the active command owner");
    CHECK((ged_exec_cancel_requested(gedp) != 0) == state->cancel,
	"cancellation remains visible until the outer command finishes");
    return BRLCAD_OK;
}

static void
owner_command_event(struct ged *gedp, const struct ged_event *UNUSED(events),
	size_t count, const struct ged_event_result *UNUSED(result), void *data)
{
    auto *state = static_cast<exec_owner_observation *>(data);
    ++state->deliveries;
    CHECK(count == 1 && ged_exec_active(gedp) && state->pre > state->post &&
	state->owner == std::this_thread::get_id(),
	"immediate events are delivered on the owner before the post-callback");
}

static void
test_command_owner_dispatch(struct ged *gedp)
{
    exec_owner_observation state;
    CHECK(ged_exec_owner_dispatch_set(gedp, command_owner_dispatch, &state),
	"command owner dispatcher installs");
    int task_result = 37;
    CHECK(ged_exec_owner_invoke(gedp, [](void *data) -> int {
	return *static_cast<const int *>(data);
    }, &task_result) == task_result,
	"owner dispatch preserves the task result");
    CHECK(ged_clbk_set(gedp, "ls", BU_CLBK_PRE, owner_pre_command, &state) == BRLCAD_OK &&
	ged_clbk_set(gedp, "ls", BU_CLBK_POST, owner_post_command, &state) == BRLCAD_OK,
	"command callbacks install");
    const auto token = ged_event_observer_add(gedp, GED_EVENT_OBSERVER_POST_RECONCILE,
	owner_command_event, &state);
    const char *command[] = {"ls"};
    CHECK(token && ged_exec(gedp, 1, command) == BRLCAD_OK,
	"command and owner callbacks complete");
    CHECK(!ged_exec_active(gedp) && !ged_exec_cancel_request(gedp),
	"the finished command is no longer cancellable");
    state.cancel = false;
    CHECK(ged_exec(gedp, 1, command) == BRLCAD_OK && state.pre == 2 &&
	state.post == 2 && state.deliveries == 2, "the next command starts clean");

    state.skip = true;
    CHECK(ged_exec(gedp, 1, command) == BRLCAD_ERROR && !ged_exec_active(gedp) &&
	state.deliveries == 2, "a dispatcher cannot silently skip callbacks");
    CHECK(ged_db_change_update(gedp) == GED_DB_CHANGE_EFFECT_ERROR,
	"a skipped reconciliation reports an error");
    auto *pending = ged_db_change_set_create(gedp, 0);
    CHECK(ged_db_change_set_revision(pending) != 0,
	"a skipped reconciliation retains its pending changes");
    ged_db_change_set_destroy(pending);
    CHECK(ged_event_observer_remove(gedp, token), "owner event observer is removed");
    CHECK(ged_clbk_set(gedp, "ls", BU_CLBK_PRE, nullptr, nullptr) == GED_OVERRIDE &&
	ged_clbk_set(gedp, "ls", BU_CLBK_POST, nullptr, nullptr) == GED_OVERRIDE,
	"command callbacks are cleared");
    CHECK(ged_exec_owner_dispatch_set(gedp, nullptr, nullptr), "owner dispatcher is cleared");
}

static struct ged_db_change_set *
test_headless_journal(struct ged *gedp)
{
    CHECK(!ged_scene_available(gedp) && ged_db_change_available(gedp),
	"headless GED owns a journal");
    auto *snapshot = ged_db_change_set_create(gedp, 0);
    const uint64_t revision = ged_db_change_set_revision(snapshot);
    CHECK(revision && ged_db_change_set_object_count(snapshot,
	    GED_DB_CHANGE_OBJECT_MODIFIED) == 1, "headless journal records command changes");
    CHECK(ged_db_change_acknowledge(gedp, revision),
	"headless journal accepts acknowledgement");
    auto *pending = ged_db_change_set_create(gedp, 0);
    CHECK(ged_db_change_set_revision(pending) == revision,
	"acknowledgement cannot discard unreconciled changes");
    ged_db_change_set_destroy(pending);

    CHECK(ged_db_change_update(gedp) == GED_DB_CHANGE_EFFECT_NONE,
	"headless changes reconcile without drawing work");
    pending = ged_db_change_set_create(gedp, 0);
    CHECK(pending && ged_db_change_set_revision(pending) == 0,
	"headless update releases reconciled history");
    ged_db_change_set_destroy(pending);

    constexpr size_t published_batches = 5000;
    struct ged_event event;
    ged_event_init(&event);
    event.kind = GED_EVENT_DATABASE_METADATA_CHANGED;
    size_t published = 0;
    while (published < published_batches &&
	   ged_event_publish(gedp, &event, 1, nullptr) == GED_EVENT_OK)
	++published;
    pending = ged_db_change_set_create(gedp, revision);
    CHECK(published == published_batches &&
	ged_db_change_set_revision(pending) == revision + published_batches &&
	(ged_db_change_set_flags(pending) & GED_DB_CHANGE_REBUILD),
	"retention overflow signals rebuild through the latest revision");
    ged_db_change_set_destroy(pending);
    return snapshot;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    CHECK(argc == 1, "test takes no arguments");

    struct ged context;
    ged_init(&context);
    test_batching_and_payloads(&context);
    test_phase_order_and_removal(&context);
    test_reentrancy_and_owner_dispatch(&context);
    test_concurrent_publication(&context);
    test_reentrant_batch(&context);
    test_librt_bridge();
    test_dbi_change_inventory();
    test_dbi_duplicate_instances();
    test_move_all_events();

    struct db_i *owner_db = db_open_inmem();
    CHECK(owner_db, "owner dispatch test database is available");
    if (owner_db) {
	struct bu_vls address = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&address, "%p", static_cast<void *>(owner_db));
	struct ged *owner_context = ged_open("inmem", bu_vls_cstr(&address), 0);
	bu_vls_free(&address);
	CHECK(owner_context, "owner dispatch test context opens");
	if (owner_context) {
	    test_command_owner_dispatch(owner_context);
	    auto *snapshot = test_headless_journal(owner_context);
	    ged_close(owner_context);
	    CHECK(BU_STR_EQUAL(ged_db_change_set_object_at(snapshot,
		GED_DB_CHANGE_OBJECT_MODIFIED, 0), "owner.s"),
		"journal snapshots own their names after GED closes");
	    ged_db_change_set_destroy(snapshot);
	} else {
	    db_close(owner_db);
	}
    }

    CHECK(ged_event_batch_end(&context, nullptr) == GED_EVENT_INVALID,
	"ending a nonexistent batch is rejected");
    CHECK(ged_event_publish(&context, nullptr, 0, nullptr) ==
	GED_EVENT_INVALID, "empty publication is rejected");
    ged_free(&context);

    if (failures)
	bu_log("%d event test failure(s)\n", failures);
    return failures ? 1 : 0;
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
