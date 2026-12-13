/*                D B I _ S T A T E . C P P
 * BRL-CAD
 *
 * Copyright (c) 1990-2026 United States Government as represented by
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
/** @addtogroup ged_db*/
/** @{ */
/** @file libged/dbi_state.cpp
 *
 * Maintain and manage an in-memory representation of the database hierarchy.
 * Main utility of this is to make commonly needed hierarchy/attribute
 * information available to applications without having to crack combs from
 * disk during a standard tree walk.
 */

#include "common.h"

#include <algorithm>
#include <map>
#include <thread>
#include <fstream>
#include <sstream>

extern "C" {
#include "lmdb.h"
}

#include "./alphanum.h"

#include "vmath.h"
#include "bu/app.h"
#include "bu/color.h"
#include "bu/hash.h"
#include "bu/path.h"
#include "bu/opt.h"
#include "bu/sort.h"
#include "bg/plane.h"
#include "bv/lod.h"
#include "raytrace.h"
#include "ged/defines.h"
#include "ged/selection.h"
#include "ged/view.h"
#include "./ged_private.h"

#include "./dbi.h"

extern "C" void draw_free_data(struct bv_scene_obj *);

// Subdirectory in BRL-CAD cache to Dbi state data
#define DBI_CACHEDIR ".Dbi"

// Maximum database size.
#define CACHE_MAX_DB_SIZE 4294967296

// Define what format of the cache is current - if it doesn't match, we need
// to wipe and redo.  Format 1 caches could record an unparseable color
// attribute as black.
#define CACHE_CURRENT_FORMAT 2

/* There are various individual pieces of data in the cache associated with
 * each object key.  For lookup they use short suffix strings to distinguish
 * them - we define those strings here to have consistent definitions for use
 * in multiple functions.
 *
 * Changing any of these requires incrementing CACHE_CURRENT_FORMAT. */
#define CACHE_OBJ_BOUNDS "bb"
#define CACHE_REGION_ID "rid"
#define CACHE_REGION_FLAG "rf"
#define CACHE_INHERIT_FLAG "if"
#define CACHE_COLOR "c"

struct ged_draw_cache {
    MDB_env *env;
    MDB_txn *txn;
    MDB_dbi dbi;
    struct bu_vls *fname;
};

// One format file covers the caches of every database, so a format change
// invalidates all of them, not only the one being opened.
static void
dbi_cache_clear_all()
{
    char dir[MAXPATHLEN];
    bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, DBI_CACHEDIR, NULL);
    bu_dirclear(dir);
}

struct ged_draw_cache *
dbi_cache_open(const char *name)
{
    // Hash the input filename to generate a key for uniqueness
    struct bu_vls fname = BU_VLS_INIT_ZERO;
    bu_vls_sprintf(&fname, "%s", bu_path_normalize(name));

    unsigned long long hash = bu_data_hash(bu_vls_cstr(&fname), bu_vls_strlen(&fname)*sizeof(char));
    bu_path_component(&fname, bu_path_normalize(name), BU_PATH_BASENAME_EXTLESS);
    bu_vls_printf(&fname, "_%llu", hash);

    // Set up the container
    struct ged_draw_cache *c;
    BU_GET(c, struct ged_draw_cache);
    BU_GET(c->fname, struct bu_vls);
    bu_vls_init(c->fname);
    bu_vls_sprintf(c->fname, "%s", bu_vls_cstr(&fname));

    // Base maximum readers on an estimate of how many threads
    // we might want to fire off
    size_t mreaders = std::thread::hardware_concurrency();
    if (!mreaders)
	mreaders = 1;
    int ncpus = bu_avail_cpus();
    if (ncpus > 0 && (size_t)ncpus > mreaders)
	mreaders = (size_t)ncpus + 2;

    // Set up LMDB environments
    if (mdb_env_create(&c->env))
	goto ged_context_fail;
    if (mdb_env_set_maxreaders(c->env, mreaders))
	goto ged_context_close_fail;
    if (mdb_env_set_mapsize(c->env, CACHE_MAX_DB_SIZE))
	goto ged_context_close_fail;

    // Ensure the necessary top level dirs are present
    char dir[MAXPATHLEN];
    bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, NULL);
    if (!bu_file_exists(dir, NULL))
	bu_mkdir(dir);
    bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, DBI_CACHEDIR, NULL);
    if (!bu_file_exists(dir, NULL)) {
	bu_mkdir(dir);
    }
    bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, DBI_CACHEDIR, "format", NULL);
    if (!bu_file_exists(dir, NULL)) {
	// Note a format, so we can detect if what's there isn't compatible
	// with what this logic expects (in anticipation of future changes
	// to the on-disk format).
	FILE *fp = fopen(dir, "w");
	if (!fp)
	    goto ged_context_close_fail;
	fprintf(fp, "%d\n", CACHE_CURRENT_FORMAT);
	fclose(fp);
    } else {
	std::ifstream format_file(dir);
	size_t disk_format_version = 0;
	format_file >> disk_format_version;
	format_file.close();
	if (disk_format_version != CACHE_CURRENT_FORMAT) {
	    bu_log("Old GED drawing info cache (%zd) found - clearing\n", disk_format_version);
	    /* This also deletes the stale format file.  Without that the
	     * recursive call reads the same wrong version and recurses
	     * indefinitely, causing a stack overflow / segfault. */
	    dbi_cache_clear_all();
	    mdb_env_close(c->env);
	    bu_vls_free(&fname);
	    bu_vls_free(c->fname);
	    BU_PUT(c->fname, struct bu_vls);
	    BU_PUT(c, struct ged_draw_cache);
	    return dbi_cache_open(name);
	}
	FILE *fp = fopen(dir, "w");
	if (!fp)
	    goto ged_context_close_fail;
	fprintf(fp, "%d\n", CACHE_CURRENT_FORMAT);
	fclose(fp);
    }

      // Create the specific LMDB cache dir, if not already present
      bu_dir(dir, MAXPATHLEN, BU_DIR_CACHE, DBI_CACHEDIR, bu_vls_cstr(&fname), NULL);
      if (!bu_file_exists(dir, NULL))
          bu_mkdir(dir);

      // Need to call mdb_env_sync() at appropriate points.
      if (mdb_env_open(c->env, dir, MDB_NOSYNC, 0664))
	  goto ged_context_close_fail;

      // Success - return the context
      return c;

      // If something went wrong, clean up and return NULL
  ged_context_close_fail:
      mdb_env_close(c->env);
  ged_context_fail:
      bu_vls_free(&fname);
      bu_vls_free(c->fname);
      BU_PUT(c->fname, struct bu_vls);
      BU_PUT(c, struct ged_draw_cache);
      return NULL;
}

void
dbi_cache_close(struct ged_draw_cache *c)
{
    if (!c)
	return;
    mdb_env_close(c->env);
    bu_vls_free(c->fname);
    BU_PUT(c->fname, struct bu_vls);
    BU_PUT(c, struct ged_draw_cache);
}

static void
cache_write(struct ged_draw_cache *c, unsigned long long hash, const char *component, std::stringstream &s)
{
    if (!c || hash == 0 || !component)
	return;

    // Prepare inputs for writing
    MDB_val mdb_key;
    MDB_val mdb_data[2];
    std::string keystr = std::to_string(hash) + std::string(":") + std::string(component);
    std::string buffer = s.str();

    // As implemented this shouldn't be necessary, since all our keys are below
    // the default size limit (511)
    //if (keystr.length()*sizeof(char) > mdb_env_get_maxkeysize(c->i->lod_env))
    //  return false;

    // Write out key/value to LMDB database, where the key is the hash
    // and the value is the serialized LoD data
    char *keycstr = bu_strdup(keystr.c_str());
    void *bdata = bu_calloc(buffer.length()+1, sizeof(char), "bdata");
    memcpy(bdata, buffer.data(), buffer.length()*sizeof(char));
    mdb_txn_begin(c->env, NULL, 0, &c->txn);
    mdb_dbi_open(c->txn, NULL, 0, &c->dbi);
    mdb_key.mv_size = keystr.length()*sizeof(char);
    mdb_key.mv_data = (void *)keycstr;
    mdb_data[0].mv_size = buffer.length()*sizeof(char);
    mdb_data[0].mv_data = bdata;
    mdb_data[1].mv_size = 0;
    mdb_data[1].mv_data = NULL;
    mdb_put(c->txn, c->dbi, &mdb_key, mdb_data, 0);
    mdb_txn_commit(c->txn);
    bu_free(keycstr, "keycstr");
    bu_free(bdata, "buffer data");
}

static size_t
cache_get(struct ged_draw_cache *c, void **data, unsigned long long hash, const char *component)
{
    if (!c || !data || hash == 0 || !component)
	return 0;

    // Construct lookup key
    MDB_val mdb_key;
    MDB_val mdb_data[2];
    std::string keystr = std::to_string(hash) + std::string(":") + std::string(component);

    // As implemented this shouldn't be necessary, since all our keys are below
    // the default size limit (511)
    //if (keystr.length()*sizeof(char) > mdb_env_get_maxkeysize(c->env))
    //  return 0;
    char *keycstr = bu_strdup(keystr.c_str());
    mdb_txn_begin(c->env, NULL, 0, &c->txn);
    mdb_dbi_open(c->txn, NULL, 0, &c->dbi);
    mdb_key.mv_size = keystr.length()*sizeof(char);
    mdb_key.mv_data = (void *)keycstr;
    int rc = mdb_get(c->txn, c->dbi, &mdb_key, &mdb_data[0]);
    if (rc) {
	bu_free(keycstr, "keycstr");
	(*data) = NULL;
	return 0;
    }
    bu_free(keycstr, "keycstr");
    (*data) = mdb_data[0].mv_data;

    return mdb_data[0].mv_size;
}

static void
cache_del(struct ged_draw_cache *c, unsigned long long hash, const char *component)
{
    if (!c || hash == 0 || !component)
	return;

    // Construct lookup key
    MDB_val mdb_key;
    std::string keystr = std::to_string(hash) + std::string(":") + std::string(component);

    mdb_txn_begin(c->env, NULL, 0, &c->txn);
    mdb_dbi_open(c->txn, NULL, 0, &c->dbi);
    mdb_key.mv_size = keystr.length()*sizeof(char);
    mdb_key.mv_data = (void *)keystr.c_str();
    mdb_del(c->txn, c->dbi, &mdb_key, NULL);
    mdb_txn_commit(c->txn);
}

static void
cache_done(struct ged_draw_cache *c)
{
    if (!c)
	return;
    mdb_txn_commit(c->txn);
}


// alphanum sort
bool alphanum_cmp(const std::string &a, const std::string &b)
{
    return alphanum_impl(a.c_str(), b.c_str(), NULL) < 0;
}

struct walk_data {
    DbiState *dbis = NULL;
    std::unordered_map<unsigned long long, unsigned long long> i_count;
    mat_t *curr_mat = NULL;
    unsigned long long phash = 0;
};

static void
populate_leaf(void *client_data, const char *name, matp_t c_m, int op)
{
    struct walk_data *d = (struct walk_data *)client_data;
    struct db_i *dbip = d->dbis->dbip;
    RT_CHECK_DBI(dbip);

    std::unordered_map<unsigned long long, unsigned long long> &i_count = d->i_count;
    struct directory *dp = db_lookup(dbip, name, LOOKUP_QUIET);
    unsigned long long chash = bu_data_hash(name, strlen(name)*sizeof(char));
    i_count[chash] += 1;
    if (i_count[chash] > 1) {
	// If we've got multiple instances of the same object in the tree,
	// hash the string labeling the instance and map it to the correct
	// parent comb so we can associate it with the tree contents
	struct bu_vls iname = BU_VLS_INIT_ZERO;
	bu_vls_sprintf(&iname, "%s@%llu", name, i_count[chash] - 1);
	unsigned long long ihash = bu_data_hash(bu_vls_cstr(&iname), bu_vls_strlen(&iname)*sizeof(char));
	d->dbis->i_map[ihash] = chash;
	d->dbis->i_str[ihash] = std::string(bu_vls_cstr(&iname));
	d->dbis->p_c[d->phash].insert(ihash);
	d->dbis->p_v[d->phash].push_back(ihash);
	if (dp == RT_DIR_NULL) {
	    // Invalid comb reference - goes into map
	    d->dbis->invalid_entry_map[ihash] = std::string(bu_vls_cstr(&iname));
	} else {
	    // In case this was previously invalid, remove
	    d->dbis->invalid_entry_map.erase(ihash);
	}
	bu_vls_free(&iname);

	// For the next stages, if we have an ihash use it
	chash = ihash;

    } else {

	d->dbis->p_v[d->phash].push_back(chash);
	d->dbis->p_c[d->phash].insert(chash);
	if (dp == RT_DIR_NULL) {
	    // Invalid comb reference - goes into map
	    d->dbis->invalid_entry_map[chash] = std::string(name);
	} else {
	    // In case this was previously invalid, remove
	    d->dbis->invalid_entry_map.erase(chash);
	}

    }

    // If we have a non-IDN matrix, store it
    if (c_m) {
	for (int i = 0; i < 16; i++)
	    d->dbis->matrices[d->phash][chash].push_back(c_m[i]);
    }

    // If we have a non-UNION op, store it
    d->dbis->i_bool[d->phash][chash] = op;
}

static void
populate_walk_tree(union tree *tp, void *d, int subtract_skip, int p_op,
	void (*leaf_func)(void *, const char *, matp_t, int)
	)
{
    if (!tp)
	return;

    RT_CK_TREE(tp);

    int op = p_op;
    switch (tp->tr_op) {
	case OP_SUBTRACT:
	    op = OP_SUBTRACT;
	    break;
	case OP_INTERSECT:
	    op = OP_INTERSECT;
	    break;
    };


    switch (tp->tr_op) {
	case OP_SUBTRACT:
	    if (subtract_skip)
		return;
	    /* fall through */
	case OP_UNION:
	case OP_INTERSECT:
	case OP_XOR:
	    populate_walk_tree(tp->tr_b.tb_right, d, subtract_skip, op, leaf_func);
	    /* fall through */
	case OP_NOT:
	case OP_GUARD:
	case OP_XNOP:
	    populate_walk_tree(tp->tr_b.tb_left, d, subtract_skip, OP_UNION, leaf_func);
	    break;
	case OP_DB_LEAF:
	    (*leaf_func)(d, tp->tr_l.tl_name, tp->tr_l.tl_mat, op);
	    break;
	default:
	    bu_log("unrecognized operator %d\n", tp->tr_op);
	    bu_bomb("draw walk\n");
    }
}


DbiState::DbiState(struct ged *ged_p)
{
    bu_vls_init(&path_string);
    bu_vls_init(&hash_string);
    BU_GET(res, struct resource);
    rt_init_resource(res, 0, NULL);
    shared_vs = new BViewState(this);
    default_selected = new BSelectState(this);
    selected_sets[std::string("default")] = default_selected;
    gedp = ged_p;
    if (!gedp)
	return;
    dbip = gedp->dbip;
    if (!dbip)
	return;
    event_observer = ged_event_observer_add(gedp, GED_EVENT_OBSERVER_INTERNAL,
	DbiState::event_callback, this);
    ged_selection_presenter_set_private(gedp, DbiState::selection_present,
	this);

    // Set up cache
    dcache = dbi_cache_open(dbip->dbi_filename);

    struct directory *dp;
    FOR_ALL_DIRECTORY_START(dp, dbip)
	update_dp(dp, 0);
    FOR_ALL_DIRECTORY_END;
}


DbiState::~DbiState()
{
    if (gedp)
	ged_selection_presenter_clear_private(gedp,
	    DbiState::selection_present, this);
    if (gedp && event_observer)
	ged_event_observer_remove(gedp, event_observer);
    bu_vls_free(&path_string);
    bu_vls_free(&hash_string);
    std::unordered_map<std::string, BSelectState *>::iterator ss_it;
    for (ss_it = selected_sets.begin(); ss_it != selected_sets.end(); ss_it++) {
	delete ss_it->second;
    }
    delete shared_vs;
    rt_clean_resource_basic(NULL, res);
    BU_PUT(res, struct resource);

    if (dcache)
	dbi_cache_close(dcache);
}


void
ged_dbi_state_create_private(struct ged *gedp)
{
    if (!gedp || gedp->dbi_state)
	return;

    gedp->dbi_state = new DbiState(gedp);
}


void
ged_dbi_state_destroy_private(struct ged *gedp)
{
    if (!gedp || !gedp->dbi_state)
	return;

    delete static_cast<DbiState *>(gedp->dbi_state);
    gedp->dbi_state = NULL;
}


int
DbiState::selection_present(struct ged *gedp, void *client_data)
{
    DbiState *dbis = (DbiState *)client_data;
    if (!dbis || dbis->gedp != gedp)
	return 0;
    return dbis->selection_sync() ? 1 : 0;
}


bool
DbiState::selection_sync(
    const std::unordered_set<unsigned long long> *legacy_paths)
{
    size_t active_count = ged_selection_hashes(gedp, NULL,
	GED_SELECTION_HASH_ACTIVE_PATH, NULL, 0);
    std::vector<ged_db_index_id> active_ids(active_count);
    if (active_count)
	(void)ged_selection_hashes(gedp, NULL,
	    GED_SELECTION_HASH_ACTIVE_PATH, active_ids.data(),
	    active_ids.size());

    std::unordered_set<unsigned long long> active_paths(active_ids.begin(),
	active_ids.end());
    const std::unordered_set<unsigned long long> *compat_paths = legacy_paths;
    if (!compat_paths && default_selected)
	compat_paths = &default_selected->active_paths;
    if (compat_paths)
	active_paths.insert(compat_paths->begin(), compat_paths->end());

    std::unordered_set<BViewState *> view_states_set;
    struct bu_ptbl *views = bv_set_views(&gedp->ged_views);
    for (size_t i = 0; i < BU_PTBL_LEN(views); i++) {
	struct bview *view = (struct bview *)BU_PTBL_GET(views, i);
	view_states_set.insert(get_view_state(view));
    }

    bool illumination_changed = false;
    for (BViewState *view_state : view_states_set) {
	if (view_state && view_state->sync_illumination(active_paths))
	    illumination_changed = true;
    }
    return illumination_changed;
}


void
DbiState::populate_maps(struct directory *dp, unsigned long long phash, int reset)
{
    if (!(dp->d_flags & RT_DIR_COMB))
	return;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator pv_it;
    pc_it = p_c.find(phash);
    pv_it = p_v.find(phash);
    if (pc_it == p_c.end() || pv_it != p_v.end() || reset) {
	if (reset && pc_it != p_c.end()) {
	    pc_it->second.clear();
	}
	if (reset && pv_it != p_v.end()) {
	    pv_it->second.clear();
	}
	struct rt_db_internal in;
	if (rt_db_get_internal(&in, dp, dbip, NULL) < 0)
	    return;
	struct rt_comb_internal *comb = (struct rt_comb_internal *)in.idb_ptr;
	if (bu_vls_strlen(&comb->shader))
	    shaders[phash] = {bu_vls_cstr(&comb->shader), comb->inherit != 0};
	else
	    shaders.erase(phash);
	if (!comb->tree) {
	    rt_db_free_internal(&in);
	    return;
	}

	std::unordered_map<unsigned long long, unsigned long long> i_count;
	struct walk_data d;
	d.dbis = this;
	d.phash = phash;
	populate_walk_tree(comb->tree, (void *)&d, 0, OP_UNION, populate_leaf);
	rt_db_free_internal(&in);
    }
}

unsigned long long
DbiState::path_hash(std::vector<unsigned long long> &path, size_t max_len)
{
    size_t mlen = (max_len) ? max_len : path.size();
    return bu_data_hash(path.data(), mlen * sizeof(unsigned long long));
}

static void
fp_path_split(std::vector<std::string> &objs, const char *str)
{
    std::string s(str);
    while (s.length() && s.c_str()[0] == '/')
	s.erase(0, 1);  //Remove leading slashes

    std::string nstr;
    bool escaped = false;
    for (size_t i = 0; i < s.length(); i++) {
	if (s[i] == '\\') {
	    if (escaped) {
		nstr.push_back(s[i]);
		escaped = false;
		continue;
	    }
	    escaped = true;
	    continue;
	}
	if (s[i] == '/' && !escaped) {
	    if (nstr.length())
		objs.push_back(nstr);
	    nstr.clear();
	    continue;
	}
	nstr.push_back(s[i]);
	escaped = false;
    }
    if (nstr.length())
	objs.push_back(nstr);
}

static std::string
name_deescape(std::string &name)
{
    std::string s(name);
    std::string nstr;

    for (size_t i = 0; i < s.length(); i++) {
	if (s[i] == '\\') {
	    if ((i+1) < s.length())
		nstr.push_back(s[i+1]);
	    i++;
	} else {
	    nstr.push_back(s[i]);
	}
    }

    return nstr;
}

// This is a full (and more expensive) check to ensure
// a path has no cycles anywhere in it.
static bool
path_cyclic(std::vector<unsigned long long> &path)
{
    if (path.size() == 1)
	return false;
    int i = path.size() - 1;
    while (i > 0) {
	int j = i - 1;
	while (j >= 0) {
	    if (path[i] == path[j])
		return true;
	    j--;
	}
	i--;
    }
    return false;
}

// This version of the cyclic check assumes the path entries other than the
// last one are OK, and checks only against that last entry.
static bool
path_addition_cyclic(std::vector<unsigned long long> &path)
{
    if (path.size() == 1)
	return false;
    int new_entry = path.size() - 1;
    int i = new_entry - 1;
    while (i >= 0) {
	if (path[new_entry] == path[i])
	    return true;
	i--;
    }
    return false;
}


static size_t
path_elements(std::vector<std::string> &elements, const char *path)
{
    std::vector<std::string> substrs;
    fp_path_split(substrs, path);
    for (size_t i = 0; i < substrs.size(); i++) {
	std::string cleared = name_deescape(substrs[i]);
	elements.push_back(cleared);
    }
    return elements.size();
}

std::vector<unsigned long long>
DbiState::digest_path(const char *path)
{
    // If no path, nothing to process
    if (!path)
	return std::vector<unsigned long long>();

    // Digest the string into individual path elements
    std::vector<std::string> elements;
    path_elements(elements, path);

    // Convert the string elements into hash elements
    std::vector<unsigned long long> phe;
    struct bu_vls hname = BU_VLS_INIT_ZERO;
    for (size_t i = 0; i < elements.size(); i++) {
	bu_vls_sprintf(&hname, "%s", elements[i].c_str());
	phe.push_back(bu_data_hash(bu_vls_cstr(&hname), bu_vls_strlen(&hname)*sizeof(char)));
    }
    bu_vls_free(&hname);

    // If we're cyclic, path is invalid
    if (path_cyclic(phe))
	return std::vector<unsigned long long>();

    // parent/child relationship validate
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    std::unordered_map<unsigned long long, unsigned long long>::iterator i_it;
    unsigned long long phash = phe[0];
    for (size_t i = 1; i < phe.size(); i++) {
	pc_it = p_c.find(phash);
	// The parent comb structure is stored only under its original name's hash - if
	// we have a numbered instance from a comb tree as a parent, we may be able to
	// map it to the correct entry with i_map.  If not, we have an invalid path.
	if (pc_it == p_c.end()) {
	    i_it = i_map.find(phash);
	    if (i_it == i_map.end())
		return std::vector<unsigned long long>();
	    phash = i_it->second;
	    pc_it = p_c.find(phash);
	    if (pc_it == p_c.end())
		return std::vector<unsigned long long>();
	}
	unsigned long long chash = phe[i];
	if (pc_it->second.find(chash) == pc_it->second.end()) {
	    bu_log("Invalid element path: %s\n", elements[i].c_str());
	    return std::vector<unsigned long long>();
	}
	phash = chash;
    }

    return phe;
}

bool
DbiState::valid_hash(unsigned long long phash)
{
    if (!phash)
	return false;

    // First, see if the hash is an instance string
    if (i_str.find(phash) != i_str.end())
	return true;

    // If we have potentially obsolete names, check those
    // before trying the dp (which may no longer be invalid)
    if (old_names.size() && old_names.find(phash) != old_names.end())
	return true;

    // If not, try the directory pointer
    if (d_map.find(phash) != d_map.end())
	return true;

    // Last option - invalid string
    if (invalid_entry_map.find(phash) != invalid_entry_map.end())
	return true;

    return false;
}

bool
DbiState::valid_hash_path(std::vector<unsigned long long> &phashes)
{
    for (size_t i = 0; i < phashes.size(); i++) {
	if (!valid_hash(phashes[i]))
	    return false;
    }
    return true;
}

bool
DbiState::print_hash(struct bu_vls *opath, unsigned long long phash)
{
    if (!phash)
	return false;

    // First, see if the hash is an instance string
    if (i_str.find(phash) != i_str.end()) {
	bu_vls_printf(opath, "%s", i_str[phash].c_str());
	return true;
    }

    // If we have potentially obsolete names, check those
    // before trying the dp (which may no longer be invalid)
    if (old_names.size() && old_names.find(phash) != old_names.end()) {
	bu_vls_printf(opath, "%s", old_names[phash].c_str());
	return true;
    }

    // If not, try the directory pointer
    if (d_map.find(phash) != d_map.end()) {
	bu_vls_printf(opath, "%s", d_map[phash]->d_namep);
	return true;
    }

    // Last option - invalid string
    if (invalid_entry_map.find(phash) != invalid_entry_map.end()) {
	bu_vls_printf(opath, "%s", invalid_entry_map[phash].c_str());
	return true;
    }

    bu_exit(EXIT_FAILURE, "DbiState::print_hash failure, dbi_state.cpp::%d - a hash not known to the database's DbiState was passed in.  This can happen when the dbip contents change and dbi_state->update() isn't called in the parent application after doing so.\n", __LINE__);
    bu_vls_printf(opath, "\nERROR!!!\n");
    return false;
}

void
DbiState::print_path(struct bu_vls *opath, std::vector<unsigned long long> &path, size_t pmax, int verbose)
{
    if (!opath || !path.size())
	return;

    bu_vls_trunc(opath, 0);
    for (size_t i = 0; i < path.size(); i++) {
	if (pmax && i == pmax)
	    break;
	if (i > 0 && verbose) {
	    std::unordered_map<unsigned long long, std::unordered_map<unsigned long long, std::vector<fastf_t>>>::iterator m_it;
	    m_it = matrices.find(path[i-1]);
	    if (m_it != matrices.end()) {
		std::unordered_map<unsigned long long, std::vector<fastf_t>>::iterator mv_it;
		mv_it = m_it->second.find(path[i]);
		if (mv_it == m_it->second.end()) {
		    bu_vls_printf(opath, "[M]");
		}
	    }
	}
	if (!print_hash(opath, path[i]))
	    continue;
	if (i < path.size() - 1 && (!pmax || i < pmax - 1))
	    bu_vls_printf(opath, "/");
    }
}

const char *
DbiState::pathstr(std::vector<unsigned long long> &path, size_t pmax)
{
    bu_vls_trunc(&path_string, 0);
    print_path(&path_string, path, pmax);
    return bu_vls_cstr(&path_string);
}


const char *
DbiState::hashstr(unsigned long long hash)
{
    bu_vls_trunc(&hash_string, 0);
    print_hash(&hash_string, hash);
    return bu_vls_cstr(&hash_string);
}

unsigned int
DbiState::color_int(struct bu_color *c)
{
    if (!c)
	return 0;
    int r, g, b;
    bu_color_to_rgb_ints(c, &r, &g, &b);
    unsigned int colors = r + (g << 8) + (b << 16);
    return colors;
}

int
DbiState::int_color(struct bu_color *c, unsigned int cval)
{
    if (!c)
	return 0;

    int r, g, b;
    r = cval & 0xFF;
    g = (cval >> 8) & 0xFF;
    b = (cval >> 16) & 0xFF;

    unsigned char lrgb[3];
    lrgb[0] = (unsigned char)r;
    lrgb[1] = (unsigned char)g;
    lrgb[2] = (unsigned char)b;

    return bu_color_from_rgb_chars(c, lrgb);
}

void
DbiState::clear_cache(unsigned long long hash)
{
    if (!hash || !dcache)
	return;

    cache_del(dcache, hash, CACHE_OBJ_BOUNDS);
    cache_del(dcache, hash, CACHE_REGION_ID);
    cache_del(dcache, hash, CACHE_REGION_FLAG);
    cache_del(dcache, hash, CACHE_INHERIT_FLAG);
    cache_del(dcache, hash, CACHE_COLOR);

    bboxes.erase(hash);
    region_id.erase(hash);
    c_inherit.erase(hash);
    rgb.erase(hash);
}

void
DbiState::clear_lod_cache(const std::string &name)
{
    if (!gedp || !gedp->ged_lod || name.empty())
	return;

    unsigned long long key = bv_mesh_lod_key_get(gedp->ged_lod,
	name.c_str());
    if (key)
	bv_mesh_lod_clear_cache(gedp->ged_lod, key);
}

unsigned long long
DbiState::invalidate_caches(const std::string &name)
{
    unsigned long long hash = bu_data_hash(name.c_str(), name.size());
    clear_cache(hash);
    clear_lod_cache(name);
    return hash;
}

unsigned long long
DbiState::update_dp(struct directory *dp, int reset)
{
    if (dp->d_flags & DB_LS_HIDDEN)
	return 0;

    // Set up to go from hash back to name
    unsigned long long hash = bu_data_hash(dp->d_namep, strlen(dp->d_namep)*sizeof(char));
    d_map[hash] = dp;

    // Clear any (possibly) state bbox.  bbox calculation
    // can be expensive, so defer it until it's needed
    bboxes.erase(hash);

    // Encode hierarchy info if this is a comb
    if (dp->d_flags & RT_DIR_COMB)
	populate_maps(dp, hash, reset);

    // Check for various drawing related attributes
    // Ideally, if we have enough info, we'd like to avoid loading
    // the avs.  See if we can get away with it using dcache
    struct bu_attribute_value_set c_avs = BU_AVS_INIT_ZERO;
    bool loaded_avs = false;
    bool avs_readable = true;
    // Read the attributes at most once, and only for values the cache
    // could not supply.  An unreadable set is reported and treated as
    // empty, so the object still draws with default settings.
    auto load_avs = [&]() {
	if (loaded_avs)
	    return;
	if (db5_get_attributes(dbip, &c_avs, dp) < 0) {
	    bu_log("DbiState::update_dp: cannot read attributes of %s\n", dp->d_namep);
	    avs_readable = false;
	}
	loaded_avs = true;
    };
    // Defaults that stand in for unreadable attributes are not cached, so
    // a later update reads the attributes again instead of keeping them.
    auto cache_value = [&](const char *key, const void *value, size_t size) {
	if (!avs_readable)
	    return;
	std::stringstream s;
	s.write(static_cast<const char *>(value), size);
	cache_write(dcache, hash, key, s);
    };
    region_id.erase(hash);
    c_inherit.erase(hash);
    rgb.erase(hash);

    // First, check the dcache for all remaining needed values
    const char *b = NULL;
    size_t bsize = 0;

    bool need_region_id_avs = true;
    bool need_region_flag_avs = true;
    bool need_color_inherit_avs = true;
    bool need_cval_avs = true;

    int region_flag = 0;
    int attr_region_id = -1;
    int color_inherit = 0;
    unsigned int cval = INT_MAX;

    bsize = cache_get(dcache, (void **)&b, hash, CACHE_REGION_ID);
    if (bsize == sizeof(attr_region_id)) {
	memcpy(&attr_region_id, b, sizeof(attr_region_id));
	need_region_id_avs = false;
    }
    cache_done(dcache);

    bsize = cache_get(dcache, (void **)&b, hash, CACHE_REGION_FLAG);
    if (bsize == sizeof(region_flag)) {
	memcpy(&region_flag, b, sizeof(region_flag));
	need_region_flag_avs = false;
    }
    cache_done(dcache);

    bsize = cache_get(dcache, (void **)&b, hash, CACHE_INHERIT_FLAG);
    if (bsize == sizeof(color_inherit)) {
	memcpy(&color_inherit, b, sizeof(color_inherit));
	need_color_inherit_avs = false;
    }
    cache_done(dcache);

    bsize = cache_get(dcache, (void **)&b, hash, CACHE_COLOR);
    if (bsize == sizeof(cval)) {
	memcpy(&cval, b, sizeof(cval));
	need_cval_avs = false;
    }
    cache_done(dcache);


    if (need_region_flag_avs) {
	load_avs();
	// Check for region flag.
	const char *region_flag_str = bu_avs_get(&c_avs, "region");
	if (region_flag_str && (BU_STR_EQUAL(region_flag_str, "R") || BU_STR_EQUAL(region_flag_str, "1"))) {
	    region_flag = 1;
	}

	cache_value(CACHE_REGION_FLAG, &region_flag, sizeof(region_flag));
    }


    if (need_region_id_avs) {
	load_avs();
	// Check for region id.  For drawing purposes this needs to be a number.
	const char *region_id_val = bu_avs_get(&c_avs, "region_id");
	if (region_id_val)
	    bu_opt_int(NULL, 1, &region_id_val, (void *)&attr_region_id);

	cache_value(CACHE_REGION_ID, &attr_region_id, sizeof(attr_region_id));
    }

    if (need_color_inherit_avs) {
	load_avs();
	color_inherit = (BU_STR_EQUAL(bu_avs_get(&c_avs, "inherit"), "1")) ? 1 : 0;

	cache_value(CACHE_INHERIT_FLAG, &color_inherit, sizeof(color_inherit));
    }

    if (need_cval_avs) {
	load_avs();
	// Color (note that the db_mater_head colors and a region_id may
	// override this, as might a parent comb with color and the inherit
	// flag both set.
	rgb.erase(hash);
	struct bu_color c = BU_COLOR_INIT_ZERO;
	const char *color_val = bu_avs_get(&c_avs, "color");
	if (!color_val)
	    color_val = bu_avs_get(&c_avs, "rgb");
	// An unparseable color leaves cval unset rather than black.
	if (color_val && bu_opt_color(NULL, 1, &color_val, (void *)&c) == 1) {
	    cval = color_int(&c);
	    bu_log("have color: %u\n", cval);
	}

	cache_value(CACHE_COLOR, &cval, sizeof(cval));
    }

    // If a region flag is set but a region_id is not, there is an implicit
    // assumption that the region_id is to be regarded as 0.  Not sure this
    // will always be true, but right now region table based coloring works
    // that way in existing BRL-CAD code (see the example m35.g model's
    // all.g/component/power.train/r75 for an instance of this)
    if (region_flag && attr_region_id == -1)
	attr_region_id = 0;


    if (attr_region_id != -1)
	region_id[hash] = attr_region_id;
    if (color_inherit)
	c_inherit[hash] = color_inherit;
    if (cval != INT_MAX)
	rgb[hash] = cval;

    // Done with attributes
    if (loaded_avs) {
	bu_log("Had to load avs\n");
	bu_avs_free(&c_avs);
    }
    return hash;
}

bool
DbiState::path_color(struct bu_color *c, std::vector<unsigned long long> &elements)
{
    // This may not be how we'll always want to do this, but at least for the
    // moment (to duplicate observed MGED behavior) the first region_id seen
    // along the path with an active color in the database material table trumps
    // all other color values set by any other means.
    if (dbip && db_mater_head(dbip) != MATER_NULL) {
	std::unordered_map<unsigned long long, int>::iterator r_it;
	int path_region_id;
	for (size_t i = 0; i < elements.size(); i++) {
	    r_it = region_id.find(elements[i]);
	    if (r_it == region_id.end())
		continue;
	    path_region_id = r_it->second;
	    const struct mater *mp;
	    for (mp = db_mater_head(dbip); mp != MATER_NULL; mp = mp->mt_forw) {
		if (path_region_id > mp->mt_high || path_region_id < mp->mt_low)
		    continue;
		unsigned char mt[3];
		mt[0] = mp->mt_r;
		mt[1] = mp->mt_g;
		mt[2] = mp->mt_b;
		bu_color_from_rgb_chars(c, mt);
		return true;
	    }
	}
    }

    // Next, check for an inherited color.  If we have one (the behavior seen in MGED
    // appears to require a comb with both inherit and a color value set to override
    // lower colors) then we are done.
    std::unordered_map<unsigned long long, int>::iterator ci_it;
    std::unordered_map<unsigned long long, unsigned int>::iterator rgb_it;
    for (size_t i = 0; i < elements.size(); i++) {
	ci_it = c_inherit.find(elements[i]);
	if (ci_it == c_inherit.end())
	    continue;
	rgb_it = rgb.find(elements[i]);
	if (rgb_it == rgb.end())
	    continue;
	int_color(c, rgb_it->second);
	return true;
    }

    // If we don't have an inherited color, it works the other way around - the
    // lowest set color wins.  Note that a region flag doesn't automatically
    // override a lower color level - i.e. there is no implicit inherit flag
    // in a region being set on a comb.
    std::vector<unsigned long long>::reverse_iterator v_it;
    for (v_it = elements.rbegin(); v_it != elements.rend(); v_it++) {
	rgb_it = rgb.find(*v_it);
	if (rgb_it == rgb.end())
	    continue;
	int_color(c, rgb_it->second);
	return true;
    }

    // If we don't have anything else, default to red
    unsigned char mt[3];
    mt[0] = 255;
    mt[1] = 0;
    mt[2] = 0;
    bu_color_from_rgb_chars(c, mt);
    return false;
}

void
DbiState::load_texture(TextureImage &texture, const std::string &name)
{
    auto &image = texture.image;
    image.rgb = NULL;
    image.key = 0;
    texture.pixels.clear();
    const size_t channels = 3;
    if ((size_t)image.width > SIZE_MAX / (size_t)image.height / channels)
	return;
    const size_t bytes = (size_t)image.width * (size_t)image.height * channels;

    struct directory *dp = db_lookup(dbip, name.c_str(), LOOKUP_QUIET);
    if (!dp || dp->d_major_type != DB5_MAJORTYPE_BINARY_UNIF ||
	dp->d_minor_type != DB5_MINORTYPE_BINU_8BITINT_U)
	return;
    struct rt_db_internal ip;
    RT_DB_INTERNAL_INIT(&ip);
    if (rt_db_get_internal(&ip, dp, dbip, NULL) < 0)
	return;

    const auto *bin = (const struct rt_binunif_internal *)ip.idb_ptr;
    if (bin->count == bytes) {
	texture.pixels.assign(bin->u.uint8, bin->u.uint8 + bytes);
	image.rgb = texture.pixels.data();
	image.key = bu_data_hash(image.rgb, bytes);
    }
    rt_db_free_internal(&ip);
}

const struct bv_texture *
DbiState::path_texture(const std::vector<unsigned long long> &path)
{
    const std::string *shader = NULL;
    // Material inheritance stops at the first region, as it does for rt.
    for (auto hash : path) {
	auto occurrence = i_map.find(hash);
	if (occurrence != i_map.end())
	    hash = occurrence->second;
	auto entry = shaders.find(hash);
	if (entry != shaders.end()) {
	    shader = &entry->second.first;
	    if (entry->second.second)
		break;
	}
	struct directory *dp = get_hdp(hash);
	if (dp && (dp->d_flags & RT_DIR_REGION))
	    break;
    }
    if (!shader)
	return NULL;

    int argc = 0;
    const char **argv = NULL;
    if (bu_argv_from_tcl_list(shader->c_str(), &argc, &argv))
	return NULL;
    std::string options;
    if (argc == 2 && BU_STR_EQUAL(argv[0], "texture"))
	options = argv[1];
    bu_free(argv, "shader words");
    if (options.empty() || bu_argv_from_tcl_list(options.c_str(), &argc, &argv))
	return NULL;

    // Use the opaque, embedded RGB form of the texture shader.
    const int default_width = 512;
    int width = default_width;
    int height = -1;
    std::string name;
    bool valid = argc % 2 == 0;
    for (int i = 0; valid && i < argc; i += 2) {
	const char *key = argv[i];
	const char *value = argv[i+1];
	if (BU_STR_EQUAL(key, "obj") || BU_STR_EQUAL(key, "object")) {
	    name = value;
	} else if (BU_STR_EQUAL(key, "w")) {
	    valid = bu_opt_int(NULL, 1, &value, &width) == 1 && width > 0;
	} else if (BU_STR_EQUAL(key, "n") || BU_STR_EQUAL(key, "l")) {
	    valid = bu_opt_int(NULL, 1, &value, &height) == 1 && height > 0;
	} else {
	    valid = false;
	}
    }
    bu_free(argv, "texture options");
    if (!valid || name.empty())
	return NULL;
    if (height < 0)
	height = width;

    auto result = textures[name].emplace(std::make_pair(width, height), TextureImage{});
    auto &texture = result.first->second;
    if (result.second) {
	texture.image.width = width;
	texture.image.height = height;
	load_texture(texture, name);
    }
    return &texture.image;
}

bool
DbiState::path_is_subtraction(std::vector<unsigned long long> &elements)
{
    if (elements.size() < 2)
	return false;

    unsigned long long phash = elements[0];
    for (size_t i = 1; i < elements.size(); i++) {
	unsigned long long chash = elements[i];
	std::unordered_map<unsigned long long, std::unordered_map<unsigned long long, size_t>>::iterator i_it;
	i_it = i_bool.find(phash);
	if (i_it == i_bool.end())
	    return false;
	std::unordered_map<unsigned long long, size_t>::iterator ib_it;
	ib_it = i_it->second.find(chash);
	if (ib_it == i_it->second.end())
	    return false;

	if (ib_it->second == OP_SUBTRACT)
	    return true;

	phash = chash;
    }

    return false;
}

db_op_t
DbiState::bool_op(unsigned long long phash, unsigned long long chash)
{
    if (!phash)
	return DB_OP_UNION;
    size_t op = i_bool[phash][chash];
    if (op == OP_SUBTRACT) {
	return DB_OP_SUBTRACT;
    }
    if (op == OP_INTERSECT)
	return DB_OP_INTERSECT;
    return DB_OP_UNION;
}

struct directory *
DbiState::get_hdp(unsigned long long phash)
{
    if (!phash)
	return NULL;

    std::unordered_map<unsigned long long, struct directory *>::iterator d_it;
    d_it = d_map.find(phash);
    if (d_it != d_map.end()) {
	return d_it->second;
    }

    std::unordered_map<unsigned long long, unsigned long long>::iterator i_it;
    i_it = i_map.find(phash);

    if (i_it != i_map.end()) {
	d_it = d_map.find(i_it->second);
	if (d_it != d_map.end()) {
	    return d_it->second;
	}
    }

    return NULL;
}

bool
DbiState::get_matrix(matp_t m, unsigned long long p_key, unsigned long long i_key)
{
    if (UNLIKELY(!m || p_key == 0 || i_key == 0))
	return false;

    std::unordered_map<unsigned long long, std::unordered_map<unsigned long long, std::vector<fastf_t>>>::iterator m_it;
    std::unordered_map<unsigned long long, std::vector<fastf_t>>::iterator mv_it;
    m_it = matrices.find(p_key);
    if (m_it == matrices.end())
	return false;
    mv_it = m_it->second.find(i_key);
    if (mv_it == m_it->second.end())
	return false;

    // If we got this far, we have an index into the matrices vector.  Assign
    // the result to m
    std::vector<fastf_t> &mv = mv_it->second;
    for (size_t i = 0; i < 16; i++)
	m[i] = mv[i];

    return true;
}

bool
DbiState::get_path_matrix(matp_t m, std::vector<unsigned long long> &elements)
{
    bool have_mat = false;
    if (UNLIKELY(!m))
	return have_mat;

    MAT_IDN(m);
    if (elements.size() < 2)
	return have_mat;

    unsigned long long phash = elements[0];
    for (size_t i = 1; i < elements.size(); i++) {
	unsigned long long chash = elements[i];
	mat_t nm;
	MAT_IDN(nm);
	bool got_mat = get_matrix(nm, phash, chash);
	if (got_mat) {
	    mat_t cmat;
	    bn_mat_mul(cmat, m, nm);
	    MAT_COPY(m, cmat);
	    have_mat = true;
	}
	phash = chash;
    }

    return have_mat;
}

static void
extend_instance_bbox(point_t *bbmin, point_t *bbmax, const mat_t mat,
	const point_t local_min, const point_t local_max)
{
    if (mat) {
	bg_rotate_bbox(*bbmin, *bbmax, mat, local_min, local_max);
    } else {
	VMINMAX(*bbmin, *bbmax, local_min);
	VMINMAX(*bbmin, *bbmax, local_max);
    }
}

bool
DbiState::get_bbox(point_t *bbmin, point_t *bbmax, matp_t curr_mat, unsigned long long hash)
{

    if (UNLIKELY(!bbmin || !bbmax || hash == 0))
	return false;

    bool ret = false;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    std::unordered_set<unsigned long long>::iterator s_it;
    unsigned long long key = hash;
    // First, see if this is an instance we need to translate to its canonical
    // .g database name
    if (i_map.find(hash) != i_map.end())
	key = i_map[hash];

    // See if we have a direct bbox lookup available
    std::unordered_map<unsigned long long, std::vector<fastf_t>>::iterator b_it;
    b_it = bboxes.find(key);
    if (b_it != bboxes.end()) {
	point_t lbmin, lbmax;
	lbmin[X] = b_it->second[0];
	lbmin[Y] = b_it->second[1];
	lbmin[Z] = b_it->second[2];
	lbmax[X] = b_it->second[3];
	lbmax[Y] = b_it->second[4];
	lbmax[Z] = b_it->second[5];

	extend_instance_bbox(bbmin, bbmax, curr_mat, lbmin, lbmax);
	return true;
    }

    // We might have a comb.  If that's the case, we need to work
    // through the hierarchy to get the bboxes of the children.
    pc_it = p_c.find(key);
    if (pc_it != p_c.end()) {
	// Have comb children - incorporate each one
	for (s_it = pc_it->second.begin(); s_it != pc_it->second.end(); s_it++) {
	    unsigned long long child_hash = *s_it;
	    // See if we have a matrix for this case - if so, we need to
	    // incorporate it
	    mat_t nm;
	    MAT_IDN(nm);
	    bool have_mat = get_matrix(nm, key, child_hash);
	    if (have_mat) {
		// Construct new "current" matrix
		if (curr_mat) {
		    // If we already have a non-IDN matrix from parent
		    // path elements, we need to multiply the matrices
		    // to accumulate the position changes
		    mat_t om;
		    MAT_COPY(om, curr_mat);
		    bn_mat_mul(curr_mat, om, nm);
		    if (get_bbox(bbmin, bbmax, curr_mat, child_hash))
			ret = true;
		    MAT_COPY(curr_mat, om);
		} else {
		    // If this is the first non-IDN matrix, we don't
		    // need to combine it with parent matrices
		    if (get_bbox(bbmin, bbmax, nm, child_hash))
			ret = true;
		}
	    } else {
		if (get_bbox(bbmin, bbmax, curr_mat, child_hash))
		    ret = true;
	    }
	}
    }

    // When we have an object that is not a comb, look up its pre-calculated
    // box and incorporate it into bmin/bmax.
    point_t bmin, bmax;
    bool have_bbox = false;

    // First, check the dcache
    const char *b = NULL;
    size_t bsize = cache_get(dcache, (void **)&b, hash, CACHE_OBJ_BOUNDS);
    if (bsize) {
	if (bsize != (sizeof(bmin) + sizeof(bmax))) {
	    bu_log("Incorrect data size found loading cached bounds data\n");
	} else {
	    memcpy(&bmin, b, sizeof(bmin));
	    b += sizeof(bmin);
	    memcpy(&bmax, b, sizeof(bmax));
	    //bu_log("cached: bmin: %f %f %f bbmax: %f %f %f\n", V3ARGS(bmin), V3ARGS(bmax));
	    have_bbox = true;
	}
    }
    cache_done(dcache);


    // This calculation can be expensive.  If we've already
    // got it stashed as part of LoD processing, use that
    // version.
    struct directory *dp = get_hdp(hash);
    if (!dp)
	return false;
    if (!have_bbox) {
	if (dp->d_major_type == DB5_MAJORTYPE_BRLCAD &&
	    dp->d_minor_type == DB5_MINORTYPE_BRLCAD_BOT && gedp->ged_lod) {
	    key = bv_mesh_lod_key_get(gedp->ged_lod, dp->d_namep);
	    if (key) {
		struct bv_mesh_lod *lod = bv_mesh_lod_create(gedp->ged_lod, key);
		if (lod) {
		    VMOVE(bmin, lod->bmin);
		    VMOVE(bmax, lod->bmax);
		    bv_mesh_lod_destroy(lod);
		    have_bbox = true;

		    std::stringstream s;
		    s.write(reinterpret_cast<const char *>(&bmin), sizeof(bmin));
		    s.write(reinterpret_cast<const char *>(&bmax), sizeof(bmax));
		    cache_write(dcache, hash, CACHE_OBJ_BOUNDS, s);
		}
	    }
	}
    }

    // No LoD - ask librt
    if (!have_bbox) {
	struct bg_tess_tol ttol = BG_TESS_TOL_INIT_ZERO;
	struct bn_tol tol = BN_TOL_INIT_TOL;
	mat_t m;
	MAT_IDN(m);
	int bret = rt_bound_instance(&bmin, &bmax, dp, dbip, &ttol, &tol, &m);
	if (bret != -1) {
	    have_bbox = true;

	    std::stringstream s;
	    s.write(reinterpret_cast<const char *>(&bmin), sizeof(bmin));
	    s.write(reinterpret_cast<const char *>(&bmax), sizeof(bmax));
	    cache_write(dcache, hash, CACHE_OBJ_BOUNDS, s);
	}
    }

    if (have_bbox) {
	for (size_t j = 0; j < 3; j++)
	    bboxes[hash].push_back(bmin[j]);
	for (size_t j = 0; j < 3; j++)
	    bboxes[hash].push_back(bmax[j]);

	extend_instance_bbox(bbmin, bbmax, curr_mat, bmin, bmax);
	ret = true;
    }

    return ret;
}

bool
DbiState::get_path_bbox(point_t *bbmin, point_t *bbmax, std::vector<unsigned long long> &elements)
{
    if (UNLIKELY(!bbmin || !bbmax || !elements.size()))
	return false;

    // Everything but the last element should be a comb - we only need to
    // assemble a matrix from the path (if there are any non-identity matrices)
    // and call get_bbox on the last element.
    bool have_mat = false;
    mat_t start_mat;
    MAT_IDN(start_mat);
    for (size_t i = 0; i < elements.size() - 1; i++) {
	mat_t nm;
	MAT_IDN(nm);
	bool got_mat = get_matrix(nm, elements[i], elements[i+1]);
	if (got_mat) {
	    mat_t cmat;
	    bn_mat_mul(cmat, start_mat, nm);
	    MAT_COPY(start_mat, cmat);
	    have_mat = true;
	}
    }
    if (have_mat) {
	return get_bbox(bbmin, bbmax, start_mat, elements[elements.size() - 1]);
    }

    return get_bbox(bbmin, bbmax, NULL, elements[elements.size() - 1]);
}

BViewState *
DbiState::get_view_state(struct bview *v)
{
    if (!v->independent)
	return shared_vs;
    if (view_states.find(v) != view_states.end())
	return view_states[v];

    BViewState *nv = new BViewState(this);
    view_states[v] = nv;
    return nv;
}

std::vector<BSelectState *>
DbiState::get_selected_states(const char *sname)
{
    std::vector<BSelectState *> ret;
    std::unordered_map<std::string, BSelectState *>::iterator ss_it;

    if (!sname || BU_STR_EQUIV(sname, "default")) {
	ret.push_back(default_selected);
	return ret;
    }

    std::string sn(sname);
    if (sn.find('*') != std::string::npos) {
	for (ss_it = selected_sets.begin(); ss_it != selected_sets.end(); ss_it++) {
	    if (bu_path_match(sname, ss_it->first.c_str(), 0)) {
		ret.push_back(ss_it->second);
	    }
	}
	return ret;
    }

    for (ss_it = selected_sets.begin(); ss_it != selected_sets.end(); ss_it++) {
	if (BU_STR_EQUIV(sname, ss_it->first.c_str())) {
	    ret.push_back(ss_it->second);
	}
    }
    if (ret.size())
	return ret;

    BSelectState *ns = new BSelectState(this);
    selected_sets[sn] = ns;
    ret.push_back(ns);
    return ret;
}

BSelectState *
DbiState::find_selected_state(const char *sname)
{
    if (!sname || BU_STR_EQUIV(sname, "default")) {
	return default_selected;
    }

    std::unordered_map<std::string, BSelectState *>::iterator ss_it;
    for (ss_it = selected_sets.begin(); ss_it != selected_sets.end(); ss_it++) {
	if (BU_STR_EQUIV(sname, ss_it->first.c_str())) {
	    return ss_it->second;
	}
    }

    return NULL;
}

void
DbiState::put_selected_state(const char *sname)
{
    if (!sname || BU_STR_EQUIV(sname, "default")) {
	default_selected->clear();
	return;
    }

    std::unordered_map<std::string, BSelectState *>::iterator ss_it;
    for (ss_it = selected_sets.begin(); ss_it != selected_sets.end(); ss_it++) {
	if (BU_STR_EQUIV(sname, ss_it->first.c_str())) {
	    delete ss_it->second;
	    selected_sets.erase(ss_it);
	    return;
	}
    }
}

std::vector<std::string>
DbiState::list_selection_sets()
{
    std::vector<std::string> ret;
    std::unordered_map<std::string, BSelectState *>::iterator ss_it;
    for (ss_it = selected_sets.begin(); ss_it != selected_sets.end(); ss_it++) {
	ret.push_back(ss_it->first);
    }
    std::sort(ret.begin(), ret.end(), &alphanum_cmp);
    return ret;
}

void
DbiState::gather_cyclic(
	std::unordered_set<unsigned long long> &cyclic,
	unsigned long long c_hash,
	std::vector<unsigned long long> &path_hashes
	)
{
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    pc_it = p_c.find(c_hash);

    path_hashes.push_back(c_hash);

    if (!path_addition_cyclic(path_hashes)) {
	/* Not cyclic - keep going */
	if (pc_it != p_c.end()) {
	    std::unordered_set<unsigned long long>::iterator c_it;
	    for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
		gather_cyclic(cyclic, *c_it, path_hashes);
	}
    } else {
	cyclic.insert(c_hash);
    }

    /* Done with branch - restore path */
    path_hashes.pop_back();
}

static int
alphanum_sort(const void *a, const void *b, void *UNUSED(data)) {
    struct directory *ga = *(struct directory **)a;
    struct directory *gb = *(struct directory **)b;
    return alphanum_impl(ga->d_namep, gb->d_namep, NULL);
}

std::vector<unsigned long long>
DbiState::tops(bool show_cyclic)
{
    std::vector<unsigned long long> ret;
    // First, get the standard tops results
    struct directory **all_paths = NULL;
    db_update_nref(gedp->dbip);
    int tops_cnt = db_ls(gedp->dbip, DB_LS_TOPS, NULL, &all_paths);
    if (all_paths) {
	bu_sort(all_paths, tops_cnt, sizeof(struct directory *), alphanum_sort, NULL);
	for (int i = 0; i < tops_cnt; i++) {
	    unsigned long long hash = bu_data_hash(all_paths[i]->d_namep, strlen(all_paths[i]->d_namep)*sizeof(char));
	    ret.push_back(hash);
	}
	bu_free(all_paths, "free db_ls output");
    }

    if (!show_cyclic)
	return ret;

    // If we also want cyclic paths, use DbiState to try and speed things up.
    // db_ls has that capability, but it has to unpack all the combs walking
    // the tree to find the answer and that results in a slow check for large
    // databases.
    std::unordered_set<unsigned long long> cyclic_paths;
    std::vector<unsigned long long> path_hashes;
    for (size_t i = 0; i < ret.size(); i++) {
	path_hashes.clear();
	gather_cyclic(cyclic_paths, ret[i], path_hashes);
    }
    std::unordered_set<unsigned long long>::iterator c_it;
    for (c_it = cyclic_paths.begin(); c_it != cyclic_paths.end(); c_it++) {
	ret.push_back(*c_it);
    }

    return ret;
}

unsigned long long
DbiState::reconcile(const DbiStateChange &change)
{
    unsigned long long ret = 0;

    if (!change.rebuild && change.added.empty() && change.modified.empty() &&
	change.removed.empty() && change.renamed.empty())
	return ret;

    // If we got this far, SOMETHING changed
    ret |= GED_DBISTATE_DB_CHANGE;

    std::unordered_set<unsigned long long>::iterator s_it;

    if (change.nref_dirty || need_update_nref) {
	db_update_nref(dbip);
	need_update_nref = false;
    }

    removed.clear();
    changed_hashes.clear();
    old_names.clear();
    for (const std::string &name : change.removed) {
	unsigned long long hash = invalidate_caches(name);
	removed.insert(hash);
	old_names[hash] = name;
    }
    for (const auto &rename : change.renamed) {
	unsigned long long hash = invalidate_caches(rename.first);
	removed.insert(hash);
	old_names[hash] = rename.first;
    }
    std::set<std::string> rebuild_names;
    if (change.rebuild) {
	std::unordered_set<unsigned long long> live;
	struct directory *dp;
	FOR_ALL_DIRECTORY_START(dp, dbip)
	    if (dp->d_flags & DB_LS_HIDDEN)
		continue;
	    rebuild_names.insert(dp->d_namep);
	    live.insert(bu_data_hash(dp->d_namep, strlen(dp->d_namep)));
	FOR_ALL_DIRECTORY_END;
	for (const auto &entry : d_map) {
	    if (!live.count(entry.first)) {
		removed.insert(entry.first);
		clear_cache(entry.first);
	    }
	}
	invalid_entry_map.clear();
    }
    const auto &modified_names = change.rebuild ? rebuild_names : change.modified;
    for (const std::string &name : modified_names) {
	unsigned long long hash = invalidate_caches(name);
	changed_hashes.insert(hash);
    }

    // Texture objects can change independently of any combination path.
    for (auto &entry : textures) {
	const std::string &name = entry.first;
	if (!change.rebuild && !change.modified.count(name) &&
	    !change.added.count(name) && !change.removed.count(name) &&
	    !change.renamed.count(name) &&
	    std::none_of(change.renamed.begin(), change.renamed.end(),
		[&name](const auto &rename) { return rename.second == name; }))
	    continue;
	for (auto &image : entry.second)
	    load_texture(image.second, name);
	ret |= GED_DBISTATE_VIEW_CHANGE;
    }

    // Update the primary data structures
    for(s_it = removed.begin(); s_it != removed.end(); s_it++) {
	bu_log("removed: %llu\n", *s_it);

	// Only references to this object become invalid.  Numbered
	// occurrences refer back to the same canonical directory hash.
	auto old_name = old_names.find(*s_it);
	if (old_name != old_names.end()) {
	    for (const auto &children : p_v) {
		for (unsigned long long child : children.second) {
		    auto occurrence = i_map.find(child);
		    if (occurrence != i_map.end())
			child = occurrence->second;
		    if (child == *s_it)
			invalid_entry_map[child] = old_name->second;
		}
	    }
	}

	d_map.erase(*s_it);
	bboxes.erase(*s_it);
	c_inherit.erase(*s_it);
	rgb.erase(*s_it);
	region_id.erase(*s_it);
	shaders.erase(*s_it);
	matrices.erase(*s_it);
	i_bool.erase(*s_it);

	// We do not clear the instance maps (i_map and i_str) since those containers do not
	// guarantee uniqueness to one child object.  To remove entries no longer
	// used anywhere in the database, we have to confirm they are no longer needed on a global
	// basis in a subsequent garbage-collect operation.

	// Entries with this hash as their key are erased.
	p_c.erase(*s_it);
	p_v.erase(*s_it);
    }

    std::set<std::string> added_names = change.added;
    for (const auto &rename : change.renamed)
	added_names.insert(rename.second);
    for (const std::string &name : added_names) {
	invalidate_caches(name);
	struct directory *dp = db_lookup(dbip, name.c_str(), LOOKUP_QUIET);
	if (dp == RT_DIR_NULL)
	    continue;
	bu_log("added: %s\n", dp->d_namep);
	unsigned long long hash = update_dp(dp, 0);

	// If this name was previously the source of an invalid reference,
	// it is no longer.
	invalid_entry_map.erase(hash);
    }

    for (const std::string &name : modified_names) {
	struct directory *dp = db_lookup(dbip, name.c_str(), LOOKUP_QUIET);
	if (dp == RT_DIR_NULL)
	    continue;
	bu_log("changed: %s\n", dp->d_namep);
	// Properties need to be updated - comb children, colors, matrices,
	// bounding box for solids, etc.
	update_dp(dp, 1);
    }

    // Garbage collect i_map and i_str
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator sk_it;
    std::unordered_set<unsigned long long> used;
    for (sk_it = p_v.begin(); sk_it != p_v.end(); sk_it++) {
	used.insert(sk_it->second.begin(), sk_it->second.end());
    }
    std::vector<unsigned long long> unused;
    std::unordered_map<unsigned long long, unsigned long long>::iterator im_it;
    for (im_it = i_map.begin(); im_it != i_map.end(); im_it++) {
	if (used.find(im_it->first) == used.end())
	    unused.push_back(im_it->first);
    }
    for (size_t i = 0; i < unused.size(); i++) {
	i_map.erase(unused[i]);
	i_str.erase(unused[i]);
    }

    // For all associated view states, execute any necessary changes to
    // view objects and lists
    std::unordered_map<BViewState *, std::unordered_set<struct bview *>> vmap;
    struct bu_ptbl *views = bv_set_views(&gedp->ged_views);
    for (size_t i = 0; i < BU_PTBL_LEN(views); i++) {
	struct bview *v = (struct bview *)BU_PTBL_GET(views, i);
	DbiState *dbis = (DbiState *)gedp->dbi_state;
	BViewState *bvs = dbis->get_view_state(v);
	if (!bvs)
	    continue;
	vmap[bvs].insert(v);
    }
    std::unordered_map<BViewState *, std::unordered_set<struct bview *>>::iterator bv_it;
    for (bv_it = vmap.begin(); bv_it != vmap.end(); bv_it++) {
	ret |= bv_it->first->redraw(NULL, bv_it->second, 1);
    }

    // Reconciliation-only state is no longer needed once views are current.
    changed_hashes.clear();
    removed.clear();
    old_names.clear();

    return ret;
}

void
DbiState::event_callback(struct ged *UNUSED(gedp),
	const struct ged_event *events, size_t event_count,
	const struct ged_event_result *UNUSED(result), void *client_data)
{
    DbiState *state = static_cast<DbiState *>(client_data);
    state->record_changes(events, event_count);
}

uint64_t
DbiState::record_changes(const struct ged_event *events, size_t event_count)
{
    DbiStateChange change;
    for (size_t i = 0; i < event_count; i++) {
	const struct ged_event &event = events[i];
	if (event.path)
	    change.paths.insert(event.path);
	switch (event.kind) {
	    case GED_EVENT_OBJECT_ADDED:
		if (event.name)
		    change.added.insert(event.name);
		change.structural = true;
		change.nref_dirty = true;
		break;
	    case GED_EVENT_OBJECT_REMOVED:
		if (event.name)
		    change.removed.insert(event.name);
		change.structural = true;
		change.nref_dirty = true;
		break;
	    case GED_EVENT_OBJECT_RENAMED:
		if (event.name && event.new_name)
		    change.renamed[event.name] = event.new_name;
		change.structural = true;
		change.nref_dirty = true;
		break;
	    case GED_EVENT_COMB_TREE_CHANGED:
		if (event.name)
		    change.modified.insert(event.name);
		change.structural = true;
		change.nref_dirty = true;
		break;
	    case GED_EVENT_COMB_INSTANCE_REMOVED:
	    case GED_EVENT_OBJECT_REFERENCES_REMOVED:
		if (event.parent_name)
		    change.modified.insert(event.parent_name);
		change.structural = true;
		change.nref_dirty = true;
		break;
	    case GED_EVENT_BATCH_REBUILD:
		change.structural = true;
		change.nref_dirty = true;
		change.rebuild = true;
		break;
	    case GED_EVENT_OBJECT_MODIFIED:
	    case GED_EVENT_OBJECT_VISIBILITY_CHANGED:
	    case GED_EVENT_ATTRIBUTE_CHANGED:
	    case GED_EVENT_MATERIAL_CHANGED:
		if (event.name)
		    change.modified.insert(event.name);
		break;
	    case GED_EVENT_DATABASE_METADATA_CHANGED:
	    case GED_EVENT_NONE:
		break;
	}
    }

    std::lock_guard<std::mutex> guard(change_mutex);
    change.revision = next_change_revision++;
    change_history.push_back(change);
    return change.revision;
}

uint64_t
DbiState::change_revision() const
{
    std::lock_guard<std::mutex> guard(change_mutex);
    return next_change_revision - 1;
}

std::vector<DbiStateChange>
DbiState::change_snapshots(uint64_t after_revision) const
{
    std::vector<DbiStateChange> snapshots;
    std::lock_guard<std::mutex> guard(change_mutex);
    for (const DbiStateChange &change : change_history) {
	if (change.revision > after_revision)
	    snapshots.push_back(change);
    }
    return snapshots;
}

void
DbiState::acknowledge_changes(uint64_t revision)
{
    std::lock_guard<std::mutex> guard(change_mutex);
    revision = std::min(revision, reconciled_change_revision);
    while (!change_history.empty() &&
	change_history.front().revision <= revision)
	change_history.pop_front();
}

unsigned long long
DbiState::reconcile_changes()
{
    std::vector<DbiStateChange> snapshots;
    {
	std::lock_guard<std::mutex> guard(change_mutex);
	for (const DbiStateChange &change : change_history) {
	    if (change.revision > reconciled_change_revision)
		snapshots.push_back(change);
	}
    }

    unsigned long long ret = 0;
    for (const DbiStateChange &change : snapshots) {
	ret |= reconcile(change);
	std::lock_guard<std::mutex> guard(change_mutex);
	reconciled_change_revision = std::max(reconciled_change_revision,
	    change.revision);
    }
    return ret;
}

unsigned long long
DbiState::update()
{
    const unsigned long long effects = reconcile_changes();
    acknowledge_changes(change_revision());
    return effects;
}

void
DbiState::print_leaves(
	std::set<std::string> &leaves,
	unsigned long long c_hash,
	std::vector<unsigned long long> &path_hashes
	)
{
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    path_hashes.push_back(c_hash);

    bool leaf = path_addition_cyclic(path_hashes);

    if (!leaf) {
	/* Not cyclic - keep going */
	pc_it = p_c.find(c_hash);
	if (pc_it == p_c.end()) {
	    leaf = true;
	}
    }

    if (!leaf) {
	std::unordered_set<unsigned long long>::iterator c_it;
	for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
	    print_leaves(leaves, *c_it, path_hashes);
    }

    // Print leaf
    if (leaf) {
	struct bu_vls p = BU_VLS_INIT_ZERO;
	print_path(&p, path_hashes, 0, 1);
	leaves.insert(std::string(bu_vls_cstr(&p)));
	bu_vls_free(&p);
    }

    /* Done with branch - restore path */
    path_hashes.pop_back();
}

void
DbiState::print_dbi_state(struct bu_vls *outvls, bool report_view_states)
{
    struct bu_vls *o = outvls;
    if (!o) {
	BU_GET(o, struct bu_vls);
	bu_vls_init(o);
    }

    std::vector<unsigned long long> top_objs = tops(true);
    std::set<std::string> leaves;
    // Report each path to its leaves (or to cyclic termination)
    std::vector<unsigned long long> path_hashes;
    for (size_t i = 0; i < top_objs.size(); i++) {
	path_hashes.clear();
	print_leaves(leaves, top_objs[i], path_hashes);
    }

    std::set<std::string>::iterator l_it;
    for (l_it = leaves.begin(); l_it != leaves.end(); l_it++)
	bu_vls_printf(o, "%s\n", l_it->c_str());

    if (report_view_states) {
	if (gedp->ged_gvp) {
	    BViewState *vs = get_view_state(gedp->ged_gvp);
	    bu_vls_printf(o, "\nDefault:\n");
	    vs->print_view_state(o);
	}
	if (view_states.size()) {
	    std::unordered_map<struct bview *, BViewState *>::iterator v_it;
	    std::map<std::string, std::set<BViewState *>> oviews;
	    for (v_it = view_states.begin(); v_it != view_states.end(); v_it++) {
		if (v_it->first == gedp->ged_gvp)
		    continue;
		std::string vname(bu_vls_cstr(&v_it->first->gv_name));
		oviews[vname].insert(v_it->second);
	    }
	    if (oviews.size()) {
		bu_vls_printf(o, "\nViews:\n");
		std::map<std::string, std::set<BViewState *>>::iterator o_it;
		for (o_it = oviews.begin(); o_it != oviews.end(); o_it++) {
		    std::set<BViewState *> &vset = o_it->second;
		    if (vset.size() > 1) {
			std::cout << "Warning:  " << vset.size() << " views with name " << o_it->first << "\n";
		    }
		    std::set<BViewState *>::iterator vs_it;
		    for (vs_it = vset.begin(); vs_it != vset.end(); vs_it++) {
			bu_vls_printf(o, "\n%s:\n", o_it->first.c_str());
			(*vs_it)->print_view_state(o);
		    }
		}
	    }
	}
    }

    if (!outvls) 
	std::cout << bu_vls_cstr(o) << "\n";

    if (o != outvls) {
	bu_vls_free(o);
	BU_PUT(o, struct bu_vls);
    }
}

BViewState::BViewState(DbiState *s)
{
    dbis = s;
}

// 0 = valid, 3 = need re-eval
int
BViewState::leaf_check(
	unsigned long long c_hash,
	std::vector<unsigned long long> &path_hashes
	)
{
    if (!c_hash)
	return 0;

    bool is_removed = (dbis->removed.find(c_hash) != dbis->removed.end());
    if (is_removed)
	return 3;

    bool is_changed = (dbis->changed_hashes.find(c_hash) != dbis->changed_hashes.end());
    if (is_changed)
	return 3;

    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    pc_it = dbis->p_c.find(c_hash);
    path_hashes.push_back(c_hash);

    if (!path_addition_cyclic(path_hashes)) {
	/* Not cyclic - keep going */
	if (pc_it != dbis->p_c.end()) {
	    std::unordered_set<unsigned long long>::iterator c_it;
	    for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
		if (leaf_check(*c_it, path_hashes))
		    return 3;
	}
    }

    return 0;
}

// 0 = valid, 1 = invalid, 2 = invalid, remain "drawn", 3 == need re-eval
int
BViewState::check_status(
	std::unordered_set<unsigned long long> *invalid_paths,
	std::unordered_set<unsigned long long> *changed_paths,
	unsigned long long path_hash,
       	std::vector<unsigned long long> &cpath,
	bool leaf_expand
	)
{
    // If nothing was removed or changed, there's nothing to tell us anything
    // is invalid - just return
    if (dbis->removed.empty() && dbis->changed_hashes.empty())
	return 0;

    bool parent_changed = false;
    for (size_t j = 0; j < cpath.size(); j++) {
	unsigned long long phash = (j > 0) ? cpath[j-1] : 0;
	unsigned long long hash = cpath[j];
	if (phash && parent_changed) {
	    // Need to see if this is still a parent of the new comb. This step
	    // is why the draw update has to come AFTER the above primitive
	    // update passes, so the comb can give us the correct, current
	    // answer.
	    bool is_parent = false;
	    if (dbis->p_c.find(phash) != dbis->p_c.end() && dbis->p_c[phash].find(hash) != dbis->p_c[phash].end())
		is_parent = true;
	    // If not we're done, whether or not the parent dp was
	    // removed from the database.
	    if (!is_parent) {
		if (invalid_paths)
		    (*invalid_paths).insert(path_hash);
		if (changed_paths)
		    (*changed_paths).erase(path_hash);
		return 1;
	    }
	    // If it's still in the comb tree, proceed with the evaluation.
	}

	const auto instance = dbis->i_map.find(hash);
	const auto object_hash = instance != dbis->i_map.end() ? instance->second : hash;
	bool is_removed = dbis->removed.count(object_hash) != 0;
	bool is_changed = dbis->changed_hashes.count(object_hash) != 0;
	if (is_removed) {
	    if (is_removed && !j) {
		// Top level removed - everything else is gone
		if (invalid_paths)
		    (*invalid_paths).insert(path_hash);
		if (changed_paths)
		    (*changed_paths).erase(path_hash);
		return 1;
	    }

	    if (is_removed && j != cpath.size()-1) {
		// If removed is first and not a leaf, erase - if we got here
		// the parent comb either wasn't changed at all or this
		// particular instance is still there; either way the state
		// here is not preservable, since the path is trying to refer
		// to a tree path which no longer exists in the hierarchy.
		if (invalid_paths)
		    (*invalid_paths).insert(path_hash);
		if (changed_paths)
		    (*changed_paths).erase(path_hash);
		return 1;
	    }
	    if (is_removed && j == cpath.size()-1) {
		// If removed is a leaf and the comb instance is intact,
		// leave "drawn" as invalid path.
		if (changed_paths)
		    (*changed_paths).insert(path_hash);
		return 2;
	    }
	}
	if (is_changed) {
	    bu_log("changed\n");
	    if (j == cpath.size()-1) {
		// Changed, but a leaf - stays drawn
		if (changed_paths)
		    (*changed_paths).insert(path_hash);
		return 0;
	    }
	    // Not a leaf - check child
	    parent_changed = true;
	    if (changed_paths)
		(*changed_paths).insert(path_hash);
	    continue;
	}

	// If we got here, reset the parent changed flag
	parent_changed = false;
    }

    // If we got through the whole path and leaf check is enabled, check if the
    // leaf of the path is a comb.  If it is, the presumption is that this path
    // is part of the active set because it is an evaluated solid, and we will
    // have to check its tree to see if anything below it changed.
    if (leaf_expand) {
	std::vector<unsigned long long> pitems = cpath;
	unsigned long long lhash = pitems[pitems.size() - 1];
	pitems.pop_back();
	int ret = leaf_check(lhash, pitems);
	if (ret == 3 && changed_paths) {
	    (*changed_paths).insert(path_hash);
	}
    }

    return 0;
}

void
BViewState::add_path(const char *path)
{
    if (!path)
	return;

    std::vector<unsigned long long> path_hashes = dbis->digest_path(path);
    add_hpath(path_hashes);
}

void
BViewState::add_hpath(std::vector<unsigned long long> &path_hashes)
{
    if (!path_hashes.size())
	return;
    staged.push_back(path_hashes);
}

void
BViewState::erase_path(int mode, int argc, const char **argv)
{
    if (!argc || !argv)
	return;

    std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator sm_it;
    for (int i = 0; i < argc; i++) {
	std::vector<unsigned long long> path_hashes = dbis->digest_path(argv[i]);
	if (!path_hashes.size())
	    continue;
	unsigned long long c_hash = path_hashes[path_hashes.size() - 1];
	path_hashes.pop_back();
	erase_hpath(mode, c_hash, path_hashes, false);
    }

    // Update info AFTER all paths are fully drawn
    cache_collapsed();
}

void
BViewState::erase_hpath(int mode, unsigned long long c_hash, std::vector<unsigned long long> &path_hashes, bool cache_collapse)
{
    std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator sm_it;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    std::unordered_map<int, std::unordered_set<unsigned long long>>::iterator m_it;
    pc_it = dbis->p_c.find(c_hash);

    path_hashes.push_back(c_hash);

    /* Cyclic - wasn't anything to draw */
    if (path_addition_cyclic(path_hashes))
	return;

    /* For some modes it's possible for combs to have evaluated objects, so
     * check regardless of whether c_hash is a solid */
    if (mode == 3 || mode == 5 || pc_it == dbis->p_c.end()) {
	unsigned long long phash = dbis->path_hash(path_hashes, 0);
	sm_it = s_map.find(phash);
	if (sm_it != s_map.end()) {
	    std::unordered_map<int, struct bv_scene_obj *>::iterator s_it;
	    if (mode < 0) {
		for (s_it = sm_it->second.begin(); s_it != sm_it->second.end(); s_it++)
		    bv_obj_put(s_it->second);
		for (m_it = drawn_paths.begin(); m_it != drawn_paths.end(); m_it++)
		    m_it->second.erase(phash);
		s_map.erase(phash);
	    } else {
		s_it = sm_it->second.find(mode);
		if (s_it != sm_it->second.end()) {
		    bv_obj_put(s_it->second);
		    sm_it->second.erase(s_it);
		    drawn_paths[mode].erase(phash);
		    s_map[phash].erase(mode);
		}
	    }

	    // In case phash is now gone from s_map check again
	    sm_it = s_map.find(phash);

	    // IFF we have removed all of the drawn elements for this path,
	    // clear it from the active sets
	    if (sm_it == s_map.end() || !sm_it->second.size()) {
		s_keys.erase(phash);
		all_drawn_paths.erase(phash);
	    }
	}
    }

    /* If we do have a comb, keep going */
    if (pc_it != dbis->p_c.end()) {
	std::unordered_set<unsigned long long>::iterator c_it;
	for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
	    erase_hpath(mode, *c_it, path_hashes, false);
    }

    /* Done with branch - restore path */
    path_hashes.pop_back();

    // Update info on drawn paths
    if (cache_collapse)
	cache_collapsed();
}

unsigned long long
BViewState::path_hash(std::vector<unsigned long long> &path, size_t max_len)
{
    return dbis->path_hash(path, max_len);
}

void
BViewState::depth_group_collapse(
	std::vector<std::vector<unsigned long long>> &collapsed,
	std::unordered_set<unsigned long long> &d_paths,
	std::unordered_set<unsigned long long> &p_d_paths,
	std::map<size_t, std::unordered_set<unsigned long long>> &depth_groups
	)
{
    // Whittle down the mode depth groups until we find not-fully-drawn
    // parents - when we find that, the children constitute non-collapsible
    // paths based on what's drawn in this mode
    while (depth_groups.size()) {
	size_t plen = depth_groups.rbegin()->first;
	if (plen == 1)
	    break;
	std::unordered_set<unsigned long long> &pckeys = depth_groups.rbegin()->second;

	// For a given depth, group the paths by parent path.  This results
	// in path sub-groups which will define for us how "fully drawn"
	// that particular parent comb instance is.
	std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>> grouped_pckeys;
	std::unordered_map<unsigned long long, unsigned long long> pcomb;
	std::unordered_set<unsigned long long>::iterator s_it;
	for (s_it = pckeys.begin(); s_it != pckeys.end(); s_it++) {
	    std::vector<unsigned long long> &pc_path = s_keys[*s_it];
	    unsigned long long ppathhash = dbis->path_hash(pc_path, plen - 1);
	    grouped_pckeys[ppathhash].insert(*s_it);
	    pcomb[ppathhash] = pc_path[plen-2];
	}

	// For each parent/child grouping, compare it against the .g ground
	// truth set.  If they match, fully drawn and we promote the path to
	// the parent depth.  If not, the paths do not collapse further and are
	// added to drawn paths.
	std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pg_it;
	for (pg_it = grouped_pckeys.begin(); pg_it != grouped_pckeys.end(); pg_it++) {

	    unsigned long long cpkey = *pg_it->second.begin();
	    std::vector<unsigned long long> check_path = s_keys[cpkey];
	    check_path.pop_back();

	    // As above, use the full path from the s_keys, but this time
	    // we're collecting the children.  This is the set we need to compare
	    // against the .g ground truth to determine fully or partially drawn.
	    std::unordered_set<unsigned long long> g_children;
	    std::unordered_set<unsigned long long> &g_pckeys = pg_it->second;
	    for (s_it = g_pckeys.begin(); s_it != g_pckeys.end(); s_it++) {
		std::vector<unsigned long long> &pc_path = s_keys[*s_it];
		g_children.insert(pc_path[plen-1]);
	    }

	    // Do the check against the .g comb children info - the "ground truth"
	    // that defines what must be present for a fully drawn comb
	    bool is_fully_drawn = true;
	    std::unordered_set<unsigned long long> &ground_truth = dbis->p_c[pcomb[pg_it->first]];
	    for (s_it = ground_truth.begin(); s_it != ground_truth.end(); s_it++) {
	    }
	    for (s_it = ground_truth.begin(); s_it != ground_truth.end(); s_it++) {
		if (g_children.find(*s_it) == g_children.end()) {
		    is_fully_drawn = false;
		    break;
		}
	    }

	    // All the sub-paths in this grouping are fully drawn, whether
	    // or not they define a fully drawn parent, so stash their
	    // hashes
	    for (s_it = g_pckeys.begin(); s_it != g_pckeys.end(); s_it++) {
		std::vector<unsigned long long> &path_hashes = s_keys[*s_it];
		unsigned long long thash = dbis->path_hash(path_hashes, plen);
		d_paths.insert(thash);
	    }

	    if (is_fully_drawn) {
		// If fully drawn, depth_groups[plen-1] gets the first path in
		// g_pckeys.  The path is longer than that depth, but contains
		// all the necessary information and using that approach avoids
		// the need to duplicate paths.
		depth_groups[plen - 1].insert(*g_pckeys.begin());
	    } else {
		// No further collapsing - add to final.  We must make trimmed
		// versions of the paths in case this depth holds promoted
		// paths from deeper levels, since we are duplicating the full
		// path contents.
		for (s_it = g_pckeys.begin(); s_it != g_pckeys.end(); s_it++) {
		    std::vector<unsigned long long> trimmed = s_keys[*s_it];
		    trimmed.resize(plen);
		    collapsed.push_back(trimmed);

		    // Because we're not collapsing further, any paths above this
		    // path can be considered partially drawn.
		    while (trimmed.size() - 1) {
			trimmed.pop_back();
			unsigned long long thash = dbis->path_hash(trimmed, 0);
			p_d_paths.insert(thash);
		    }
		}
	    }
	}

	// Done with this depth
	depth_groups.erase(plen);
    }

    // If we collapsed all the way to top level objects, make sure to add them
    // if they are still valid entries.  If a toplevel entry is invalid, there
    // is no parent comb to refer to it as an "invalid" object and it can no
    // longer be drawn.
    if (depth_groups.find(1) != depth_groups.end()) {
	std::unordered_set<unsigned long long> &pckeys = depth_groups[1];
	std::unordered_set<unsigned long long>::iterator s_it;
	for (s_it = pckeys.begin(); s_it != pckeys.end(); s_it++) {
	    std::vector<unsigned long long> trimmed = s_keys[*s_it];
	    trimmed.resize(1);
	    collapsed.push_back(trimmed);
	    unsigned long long thash = dbis->path_hash(trimmed, 0);
	    d_paths.insert(thash);
	}
    }
}

void
BViewState::cache_collapsed()
{
    // Group drawn paths by drawing mode type
    std::unordered_map<int, std::unordered_set<unsigned long long>> mode_map;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator sk_it;
    for (sk_it = s_keys.begin(); sk_it != s_keys.end(); sk_it++) {
	std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator s_it;
	s_it = s_map.find(sk_it->first);
	if (s_it == s_map.end())
	    continue;
	std::unordered_map<int, struct bv_scene_obj *>::iterator sm_it;
	for (sm_it = s_it->second.begin(); sm_it != s_it->second.end(); sm_it++)
	    mode_map[sm_it->first].insert(sk_it->first);
    }

    // Collapse each drawing mode until the leaf is a changed dp or not fully
    // drawn.  We must do this before the comb p_c relationships are updated in
    // the context, since we want the answers for this collapse to be from the
    // prior state, not the current state.

    // Reset containers
    mode_collapsed.clear();
    drawn_paths.clear();
    partially_drawn_paths.clear();

    // Each mode is initially processed separately, so we maintain
    // awareness of the drawing state in various modes
    std::unordered_map<int, std::unordered_set<unsigned long long>>::iterator mm_it;
    for (mm_it = mode_map.begin(); mm_it != mode_map.end(); mm_it++) {

	std::map<size_t, std::unordered_set<unsigned long long>> depth_groups;
	std::unordered_set<unsigned long long> &mode_keys = mm_it->second;;
	std::unordered_set<unsigned long long>::iterator ms_it;

	// Group paths of the same depth.  Depth == 1 paths are already
	// top level objects and need no further processing.
	for (ms_it = mode_keys.begin(); ms_it != mode_keys.end(); ms_it++) {
	    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator k_it;
	    k_it = s_keys.find(*ms_it);
	    if (k_it->second.size() == 1) {
		mode_collapsed[mm_it->first].emplace_back(1, k_it->second.front());
	        unsigned long long dhash = dbis->path_hash(k_it->second, 0);
		drawn_paths[mm_it->first].insert(dhash);
	    } else {
		depth_groups[k_it->second.size()].insert(k_it->first);
	    }
	}

	depth_group_collapse(mode_collapsed[mm_it->first], drawn_paths[mm_it->first], partially_drawn_paths[mm_it->first], depth_groups);
    }


    // Having processed all the modes, we now do the same thing without regards to
    // drawing mode, to provide "who" with a mode-agnostic list of drawn paths.
    all_collapsed.clear();
    all_drawn_paths.clear();
    all_partially_drawn_paths.clear();
    std::map<size_t, std::unordered_set<unsigned long long>> all_depth_groups;
    for (mm_it = mode_map.begin(); mm_it != mode_map.end(); mm_it++) {
	// Group paths of the same depth.  Depth == 1 paths are already
	// top level objects and need no further processing.
	std::unordered_set<unsigned long long> &mode_keys = mm_it->second;;
	std::unordered_set<unsigned long long>::iterator ms_it;
	for (ms_it = mode_keys.begin(); ms_it != mode_keys.end(); ms_it++) {
	    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator k_it;
	    k_it = s_keys.find(*ms_it);
	    if (k_it->second.size() == 1) {
		all_collapsed.emplace_back(1, k_it->second.front());
	        unsigned long long dhash = dbis->path_hash(k_it->second, 0);
		all_drawn_paths.insert(dhash);
	    } else {
		// Populate mode-agnostic container
		all_depth_groups[k_it->second.size()].insert(k_it->first);
	    }
	}
    }
    depth_group_collapse(all_collapsed, all_drawn_paths, all_partially_drawn_paths, all_depth_groups);
}

struct bv_scene_obj *
BViewState::scene_obj(
	std::unordered_set<struct bv_scene_obj *> &objs,
	int curr_mode,
	struct bv_obj_settings *vs,
	matp_t m,
       	std::vector<unsigned long long> &path_hashes,
	std::unordered_set<struct bview *> &views,
	struct bview *v
	)
{
    // Solid - scene object time
    unsigned long long phash = dbis->path_hash(path_hashes, 0);
    std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator sm_it;
    sm_it = s_map.find(phash);
    struct bv_scene_obj *sp = NULL;
    if (sm_it != s_map.end()) {

	// If we have user supplied settings, we need to do some checking
	if (vs && !vs->mixed_modes) {
	    // If we're not allowed to mix modes, we need to erase any modes
	    // that don't match the current mode
	    std::vector<unsigned long long> phashes = path_hashes;
	    if (phashes.size()) {
		unsigned long long c_hash = phashes[phashes.size() - 1];
		phashes.pop_back();
		std::unordered_set<int> erase_modes;
		std::unordered_map<int, struct bv_scene_obj *>::iterator s_it;
		for (s_it = sm_it->second.begin(); s_it != sm_it->second.end(); s_it++) {
		    if (s_it->first == curr_mode)
			continue;
		    erase_modes.insert(s_it->first);
		}
		std::unordered_set<int>::iterator e_it;
		for (e_it = erase_modes.begin(); e_it != erase_modes.end(); e_it++) {
		    erase_hpath(*e_it, c_hash, phashes, false);
		}
	    }
	}

	if (s_map[phash].find(curr_mode) != s_map[phash].end()) {
	    // Already have scene object - check it against vs
	    // settings to see if we need to update
	    sp = s_map[phash][curr_mode];
	    if (vs && vs->s_dmode == curr_mode) {
		if (sp->s_soldash && vs->draw_non_subtract_only) {
		    if (sp->s_flag != DOWN)
			sp->s_flag = DOWN;
		} else {
		    if (sp->s_flag != UP)
			sp->s_flag = UP;
		}
		if (bv_obj_settings_sync(sp->s_os, vs))
		    objs.insert(sp);
	    }

	    // Most view setting changes won't alter geometry, and adaptive
	    // drawing updating is handled via callbacks.  However, adaptive
	    // plotting enablement/disablement changes which type of objects
	    // we need.  Make sure we're synced.
	    std::unordered_set<struct bview *>::iterator v_it;
	    if (sp->csg_obj) {
		for (v_it = views.begin(); v_it != views.end(); v_it++) {
		    int have_adaptive = bv_obj_have_vo(sp, *v_it);
		    if ((*v_it)->gv_s->adaptive_plot_csg && !have_adaptive) {
			bv_obj_stale(sp);
			sp->curve_scale = -1; // Make sure a rework is triggered
			objs.insert(sp);
		    }
		    if (!(*v_it)->gv_s->adaptive_plot_csg && have_adaptive && bv_clear_view_obj(sp, *v_it)) {
			bv_obj_stale(sp);
			objs.insert(sp);
		    }
		}
	    }
	    if (sp->mesh_obj) {
		for (v_it = views.begin(); v_it != views.end(); v_it++) {
		    int have_adaptive = bv_obj_have_vo(sp, *v_it);
		    if ((*v_it)->gv_s->adaptive_plot_mesh && !have_adaptive) {
			bv_obj_stale(sp);
			objs.insert(sp);
		    }
		    if (!(*v_it)->gv_s->adaptive_plot_mesh && have_adaptive && bv_clear_view_obj(sp, *v_it)) {
			bv_obj_stale(sp);
			objs.insert(sp);
		    }
		}
	    }

	    return NULL;
	}
    }

    // No pre-existing object - make a new one
    sp = bv_obj_get(v, BV_DB_OBJS);

    // Find the leaf directory pointer
    struct directory *dp = dbis->get_hdp(path_hashes[path_hashes.size()-1]);
    if (!dp) {
	bu_log("dbi_state.cpp:%d - dp lookup failed!\n", __LINE__);
	return NULL;
    }

    // Prepare draw data
    struct rt_wdb *wdbp = wdb_dbopen(dbis->gedp->dbip, RT_WDB_TYPE_DB_DEFAULT);
    struct draw_update_data_t *ud;
    BU_GET(ud, struct draw_update_data_t);
    ud->dbip = dbis->gedp->dbip;
    ud->tol = &wdbp->wdb_tol;
    ud->ttol = &wdbp->wdb_ttol;
    ud->mesh_c = dbis->gedp->ged_lod;
    if ((curr_mode == 1 || curr_mode == 2) && dp->d_major_type == DB5_MAJORTYPE_BRLCAD &&
	dp->d_minor_type == DB5_MINORTYPE_BRLCAD_BOT && !(vs && vs->color_override))
	ud->texture = dbis->path_texture(path_hashes);
    sp->dp = dp;
    sp->s_i_data = (void *)ud;
    sp->s_free_callback = &draw_free_data;

    // Get color from path, unless we're overridden
    struct bu_color c;
    dbis->path_color(&c, path_hashes);
    bu_color_to_rgb_chars(&c, sp->s_color);
    if (vs && vs->color_override) {
	VMOVE(sp->s_color, vs->color);
    }

    // Set drawing mode
    sp->s_os->s_dmode = curr_mode;

    // Tell scene object what the current matrix is
    if (m) {
	MAT_COPY(sp->s_mat, m);
    } else {
	dbis->get_path_matrix(sp->s_mat, path_hashes);
    }

    // Assign the bounding box (needed for pre-adaptive-plot
    // autoview)
    dbis->get_path_bbox(&sp->bmin, &sp->bmax, path_hashes);

    // Adaptive also needs s_size and s_center to be set
    sp->s_center[X] = (sp->bmin[X] + sp->bmax[X]) * 0.5;
    sp->s_center[Y] = (sp->bmin[Y] + sp->bmax[Y]) * 0.5;
    sp->s_center[Z] = (sp->bmin[Z] + sp->bmax[Z]) * 0.5;
    sp->s_size = sp->bmax[X] - sp->bmin[X];
    V_MAX(sp->s_size, sp->bmax[Y] - sp->bmin[Y]);
    V_MAX(sp->s_size, sp->bmax[Z] - sp->bmin[Z]);
    sp->have_bbox = 1;

    // If we're drawing a subtraction and we're not overridden, set the
    // appropriate flag for dashed line drawing
    if (vs && !vs->draw_solid_lines_only) {
	bool is_subtract = dbis->path_is_subtraction(path_hashes);
	sp->s_soldash = (is_subtract) ? 1 : 0;
    }

    // Align with vs draw_non_subtract_only settings
    if (vs->s_dmode == curr_mode) {
        if (sp->s_soldash && vs->draw_non_subtract_only) {
            if (sp->s_flag != DOWN)
                sp->s_flag = DOWN;
        } else {
            if (sp->s_flag != UP)
                sp->s_flag = UP;
        }
    }

    // Set line width, if the user specified a non-default value
    if (vs && vs->s_line_width)
	sp->s_os->s_line_width = vs->s_line_width;

    // Set transparency
    if (vs)
	sp->s_os->transparency = vs->transparency;

    dbis->print_path(&sp->s_name, path_hashes);
    s_map[phash][sp->s_os->s_dmode] = sp;
    s_keys[phash] = path_hashes;

    // Final geometry generation is deferred - see draw_scene
    objs.insert(sp);

    return sp;
}


void
BViewState::walk_tree(
	std::unordered_set<struct bv_scene_obj *> &objs,
	unsigned long long chash,
	int curr_mode,
	struct bview *v,
	struct bv_obj_settings *vs,
	matp_t m,
       	std::vector<unsigned long long> &path_hashes,
	std::unordered_set<struct bview *> &views,
	unsigned long long *ret
	)
{
    size_t op = OP_UNION;
    std::unordered_map<unsigned long long, std::unordered_map<unsigned long long, size_t>>::iterator b_it;
    b_it = dbis->i_bool.find(path_hashes[path_hashes.size() - 1]);
    if (b_it != dbis->i_bool.end()) {
	std::unordered_map<unsigned long long, size_t>::iterator bb_it;
	bb_it = b_it->second.find(chash);
	if (bb_it != b_it->second.end()) {
	    op = bb_it->second;
	}
    }

    if (op == OP_SUBTRACT && vs && vs->draw_solid_lines_only)
	return;

    mat_t lm;
    MAT_IDN(lm);
    unsigned long long phash = path_hashes[path_hashes.size() - 1];
    dbis->get_matrix(lm, phash, chash);

    gather_paths(objs, chash, curr_mode, v, vs, m, lm, path_hashes, views, ret);
}

// Note - by the time we are using gather_paths, any existing objects
// already defined are assumed to be updated/valid - only create
// missing objects.
void
BViewState::gather_paths(
	std::unordered_set<struct bv_scene_obj *> &objs,
	unsigned long long c_hash,
	int curr_mode,
	struct bview *v,
	struct bv_obj_settings *vs,
	matp_t m,
       	matp_t lm,
	std::vector<unsigned long long> &path_hashes,
	std::unordered_set<struct bview *> &views,
	unsigned long long *ret
	)
{
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    pc_it = dbis->p_c.find(c_hash);

    struct directory *dp = dbis->get_hdp(c_hash);
    path_hashes.push_back(c_hash);

    mat_t om, nm;
    /* Update current matrix state to reflect the new branch of
     * the tree. Either we have a local matrix, or we have an
     * implicit IDN matrix. */
    MAT_COPY(om, m);
    if (lm) {
	MAT_COPY(nm, lm);
    } else {
	MAT_IDN(nm);
    }
    bn_mat_mul(m, om, nm);

    if (pc_it != dbis->p_c.end()) {
	// Two things may prevent further processing of a comb - a hidden dp, or
	// a cyclic path.
	if (dp && !(dp->d_flags & RT_DIR_HIDDEN) && pc_it->second.size() && !path_addition_cyclic(path_hashes)) {
	    /* Keep going */
	    std::unordered_set<unsigned long long>::iterator c_it;
	    for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++) {
		walk_tree(objs, *c_it, curr_mode, v, vs, m, path_hashes, views, ret);
	    }
	} else {
	    // Comb without children - (empty) scene object time
	    scene_obj(objs, curr_mode, vs, m, path_hashes, views, v);
	}
    } else {
	// Solid - scene object time
	struct bv_scene_obj *nobj = scene_obj(objs, curr_mode, vs, m, path_hashes, views, v);
	if (nobj && ret)
	    (*ret) |= GED_DBISTATE_VIEW_CHANGE;
    }
    /* Done with branch - restore path, put back the old matrix state,
     * and restore previous color settings */
    path_hashes.pop_back();
    MAT_COPY(m, om);
}

void
BViewState::clear()
{
    s_map.clear();
    s_keys.clear();
    staged.clear();
    drawn_paths.clear();
    all_drawn_paths.clear();
    partially_drawn_paths.clear();
    mode_collapsed.clear();
    all_collapsed.clear();
}

std::vector<std::string>
BViewState::list_drawn_paths(int mode, bool list_collapsed)
{
    std::unordered_map<int, std::vector<std::vector<unsigned long long>>>::iterator m_it;
    std::vector<std::string> ret;
    if (mode == -1 && list_collapsed) {
	struct bu_vls vpath = BU_VLS_INIT_ZERO;
	for (size_t i = 0; i < all_collapsed.size(); i++) {
	    dbis->print_path(&vpath, all_collapsed[i]);
	    ret.push_back(std::string(bu_vls_cstr(&vpath)));
	}
    }
    if (mode != -1 && list_collapsed) {
	m_it = mode_collapsed.find(mode);
	if (m_it == mode_collapsed.end())
	    return ret;
    	struct bu_vls vpath = BU_VLS_INIT_ZERO;
	for (size_t i = 0; i < m_it->second.size(); i++) {
	    dbis->print_path(&vpath, m_it->second[i]);
	    ret.push_back(std::string(bu_vls_cstr(&vpath)));
	}
    }
    if (mode == -1 && !list_collapsed) {
	struct bu_vls vpath = BU_VLS_INIT_ZERO;
	std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator k_it;
	for (k_it = s_keys.begin(); k_it != s_keys.end(); k_it++) {
	    dbis->print_path(&vpath, k_it->second);
	    ret.push_back(std::string(bu_vls_cstr(&vpath)));
	}
    }
    if (mode != -1 && !list_collapsed) {
	struct bu_vls vpath = BU_VLS_INIT_ZERO;
	std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator sm_it;
	for (sm_it = s_map.begin(); sm_it != s_map.end(); sm_it++) {
	    if (sm_it->second.find(mode) == sm_it->second.end())
		continue;
	    dbis->print_path(&vpath, s_keys[sm_it->first]);
	    ret.push_back(std::string(bu_vls_cstr(&vpath)));
	}
    }

    std::sort(ret.begin(), ret.end(), &alphanum_cmp);

    return ret;
}

size_t
BViewState::count_drawn_paths(int mode, bool list_collapsed)
{
    std::unordered_map<int, std::vector<std::vector<unsigned long long>>>::iterator m_it;
    if (mode == -1 && list_collapsed)
	return all_collapsed.size();

    if (mode != -1 && list_collapsed) {
	m_it = mode_collapsed.find(mode);
	if (m_it != mode_collapsed.end())
	    return m_it->second.size();
	return 0;
    }

    if (mode == -1 && !list_collapsed)
	return s_keys.size();

    if (mode != -1 && !list_collapsed) {
	std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator sm_it;
	sm_it = s_map.find(mode);
	if (sm_it != s_map.end())
	    return sm_it->second.size();
	return 0;
    }

    return 0;
}

int
BViewState::is_hdrawn(int mode, unsigned long long phash)
{
    if (mode == -1) {
	if (all_drawn_paths.find(phash) != all_drawn_paths.end())
	    return 1;
	if (all_partially_drawn_paths.find(phash) != all_partially_drawn_paths.end())
	    return 2;
	return 0;
    }

    if (drawn_paths.find(mode) == drawn_paths.end())
	return 0;

    if (drawn_paths[mode].find(phash) != drawn_paths[mode].end())
	return 1;
    if (partially_drawn_paths[mode].find(phash) != partially_drawn_paths[mode].end())
	return 2;
    return 0;
}

unsigned long long
BViewState::refresh(struct bview *v, int argc, const char **argv)
{
    if (!v)
	return 0;

    bv_log(1, "BViewState::refresh");
    // We (well, callers) need to be able to tell if the redraw pass actually
    // changed anything.
    unsigned long long ret = 0;

    // Make sure the view knows how to update the oriented bounding box
    v->gv_bounds_update = &bv_view_bounds;

    // If we have specific paths specified, the leaves of those paths
    // denote which paths need refreshing.  We need to process them
    // and turn them to hashes, so we can check the s_keys hash vectors
    // for the presence of "hashes of interest".
    //
    // Note - this is too aggressive, in that it will result in refreshing
    // of objects that have the leaf in their paths but don't match the
    // parent full path.  However, checking the full parent path is more
    // complicated without an n^2 order performance problem, so for the
    // moment we punt and use the more aggressive redraw solution.
    std::unordered_set<unsigned long long> active_hashes;
    for (int i = 0; i < argc; i++) {
	std::vector<unsigned long long> phashes = dbis->digest_path(argv[i]);
	active_hashes.insert(phashes[phashes.size() - 1]);
    }

    // Objects may be "drawn" in different ways - wireframes, shaded,
    // evaluated.  How they must be redrawn is mode dependent.
    std::unordered_map<int, std::unordered_set<unsigned long long>> mode_map;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator sk_it;
    for (sk_it = s_keys.begin(); sk_it != s_keys.end(); sk_it++) {
	std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator s_it;
	s_it = s_map.find(sk_it->first);
	if (s_it == s_map.end())
	    continue;

	// If we have specified objects, we only refresh if the path
	// involves a hash of interest
	if (active_hashes.size()) {
	    int active = 0;
	    for (size_t i = 0; i < sk_it->second.size(); i++) {
		if (active_hashes.find(sk_it->second[i]) != active_hashes.end()) {
		    active = 1;
		    break;
		}
	    }
	    if (!active)
		continue;
	}

	std::unordered_map<int, struct bv_scene_obj *>::iterator sm_it;
	for (sm_it = s_it->second.begin(); sm_it != s_it->second.end(); sm_it++) {
	    mode_map[sm_it->first].insert(sk_it->first);
	}
    }

    // Redo drawing based on current db info - color, matrix, and geometry
    std::unordered_map<int, std::unordered_set<unsigned long long>>::iterator mm_it;
    for (mm_it = mode_map.begin(); mm_it != mode_map.end(); mm_it++) {
	std::unordered_set<unsigned long long> &mkeys = mm_it->second;
	std::unordered_set<unsigned long long>::iterator k_it;
	for (k_it = mkeys.begin(); k_it != mkeys.end(); k_it++) {
	    std::vector<unsigned long long> &cp = s_keys[*k_it];
	    struct bv_scene_obj *s = NULL;
	    if (s_map.find(*k_it) != s_map.end()) {
		if (s_map[*k_it].find(mm_it->first) != s_map[*k_it].end())
		    s = s_map[*k_it][mm_it->first];
	    }
	    if (!s)
		continue;
	    struct bv_scene_obj *nso = bv_obj_get(v, BV_DB_OBJS);
	    bv_obj_sync(nso, s);
	    nso->s_i_data = s->s_i_data;
	    nso->s_free_callback = s->s_free_callback;
	    s->s_i_data = NULL;
	    s_map[*k_it].erase(mm_it->first);
	    ret = GED_DBISTATE_VIEW_CHANGE;

	    // print path name, set view - otherwise empty
	    dbis->print_path(&nso->s_name, cp);
	    nso->s_v = v;
	    nso->dp = s->dp;
	    s_map[*k_it][mm_it->first] = nso;

	    //bv_log(3, "refresh %s[%s]", bu_vls_cstr(&(nso->s_name)), bu_vls_cstr(&(v->gv_name)));
	    bu_log("refresh %s[%s]\n", bu_vls_cstr(&(nso->s_name)), bu_vls_cstr(&(v->gv_name)));
	    draw_scene(nso, v);
	    bv_obj_put(s);
	}
    }

    // Do selection sync
    BSelectState *ss = dbis->find_selected_state(NULL);
    if (ss) {
	ss->draw_sync();
	ret = GED_DBISTATE_VIEW_CHANGE;
    }

    return ret;
}

unsigned long long
BViewState::redraw(struct bv_obj_settings *vs, std::unordered_set<struct bview *> &views, int no_autoview)
{
    bv_log(1, "BViewState::redraw");
    // We (well, callers) need to be able to tell if the redraw pass actually
    // changed anything.
    unsigned long long ret = 0;

    if (!views.size())
	return 0;

    // Make sure the views know how to update the oriented bounding box
    std::unordered_set<struct bview *>::iterator v_it;
    for (v_it = views.begin(); v_it != views.end(); v_it++) {
	struct bview *v = *v_it;
	v->gv_bounds_update = &bv_view_bounds;
    }

    // For most operations on objects, we need only the current view (for
    // independent views) or a single instance of any representative view (for
    // shared state views).
    struct bview *v = NULL;
    if (views.size() == 1)
	v = (*(views.begin()));
    if (!v && views.size() > 1) {
	// If we have multiple views, we want a non-independent view
	for (v_it = views.begin(); v_it != views.end(); v_it++) {
	    struct bview *nv = *v_it;
	    if (nv->independent)
		continue;
	    v = nv;
	    break;
	}
    }

    // The principle for redrawing will be that anything that was previously
    // fully drawn should stay fully drawn, even if its tree structure has
    // changed.
    //
    // In order to accommodate autoview requirements, final geometry
    // drawing has to be delayed until after the initial scene objects are
    // created.  Make a set to track which objects we need to draw in the
    // finalization stage.
    std::unordered_set<struct bv_scene_obj *> objs;


    // First order of business is to go through already drawn solids, if any,
    // and remove no-longer-valid paths. Keep still-valid paths to avoid the
    // work of re-generating the scene objects.
    std::unordered_set<unsigned long long> invalid_paths;
    std::unordered_set<unsigned long long> changed_paths;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator sk_it;
    for (sk_it = s_keys.begin(); sk_it != s_keys.end(); sk_it++) {
	// Work down from the root of each path looking for the first changed or
	// removed entry.
	std::vector<unsigned long long> &cpath = sk_it->second;
	check_status(&invalid_paths, &changed_paths, sk_it->first, cpath, true);
    }

    // Invalid path objects we remove completely
    std::unordered_set<unsigned long long>::iterator iv_it;
    for (iv_it = invalid_paths.begin(); iv_it != invalid_paths.end(); iv_it++) {
	std::vector<unsigned long long> phashes = s_keys[*iv_it];
	if (!phashes.size())
	    continue;
	unsigned long long c_hash = phashes[phashes.size() - 1];
	phashes.pop_back();
	erase_hpath(-1, c_hash, phashes, false);
	ret |= GED_DBISTATE_VIEW_CHANGE;
    }

    // Objects may be "drawn" in different ways - wireframes, shaded, evaluated.
    // How they must be redrawn in the event of a database change is mode dependent,
    // so after removing the invalid paths we categorize active paths according to
    // which modes they are being visualized with.
    std::unordered_map<int, std::unordered_set<unsigned long long>> mode_map;
    for (sk_it = s_keys.begin(); sk_it != s_keys.end(); sk_it++) {
	std::unordered_map<unsigned long long, std::unordered_map<int, struct bv_scene_obj *>>::iterator s_it;
	s_it = s_map.find(sk_it->first);
	if (s_it == s_map.end())
	    continue;
	std::unordered_map<int, struct bv_scene_obj *>::iterator sm_it;
	for (sm_it = s_it->second.begin(); sm_it != s_it->second.end(); sm_it++) {
	    mode_map[sm_it->first].insert(sk_it->first);
	}
    }

    // Changed paths we redo based on current db info - color, matrix, and
    // geometry if the entry isn't invalid.  This is the step that ensures any
    // surviving solid objects in the drawing state are current for subsequent
    // operations (and thus valid to reuse)
    std::unordered_map<int, std::unordered_set<unsigned long long>>::iterator mm_it;
    for (mm_it = mode_map.begin(); mm_it != mode_map.end(); mm_it++) {
	for (iv_it = changed_paths.begin(); iv_it != changed_paths.end(); iv_it++) {
	    if (mm_it->second.find(*iv_it) == mm_it->second.end())
		continue;
	    std::vector<unsigned long long> &cp = s_keys[*iv_it];
	    struct bv_scene_obj *s = NULL;
	    if (s_map.find(*iv_it) != s_map.end()) {
		if (s_map[*iv_it].find(mm_it->first) != s_map[*iv_it].end()) {
		    ret = GED_DBISTATE_VIEW_CHANGE;
		    s = s_map[*iv_it][mm_it->first];
		}
	    }
	    if (dbis->invalid_entry_map.find(cp[cp.size() - 1]) != dbis->invalid_entry_map.end()) {
		if (s) {
		    // Invalid - remove any scene object geometry
		    ret = GED_DBISTATE_VIEW_CHANGE;
		    bv_obj_reset(s);
		    s->s_v = v;
		} else {
		    s = bv_obj_get(v, BV_DB_OBJS);
		    // print path name, set view - otherwise empty
		    dbis->print_path(&s->s_name, cp);
		    s->s_v = v;
		    s_map[*iv_it][mm_it->first] = s;
		}
		continue;
	    }
	    if (s) {
		// Geometry is suspect - clear to prepare for regeneration
		bv_obj_put(s);
		s_map[*iv_it].erase(mm_it->first);
		ret = GED_DBISTATE_VIEW_CHANGE;
	    }
	}
    }

    // Evaluate prior collapsed paths according to the same validity criteria,
    // then re-expand them
    std::unordered_map<int, std::vector<std::vector<unsigned long long>>>::iterator ms_it;
    for (ms_it = mode_collapsed.begin(); ms_it != mode_collapsed.end(); ms_it++) {
	std::unordered_set<size_t> active_collapsed;
	std::unordered_set<size_t> draw_invalid_collapsed;
	for (size_t i = 0; i < ms_it->second.size(); i++) {
	    std::vector<unsigned long long> &cpath = ms_it->second[i];
	    int sret = check_status(NULL, NULL, 0, cpath, true);
	    if (sret == 2)
		draw_invalid_collapsed.insert(i);
	    if (sret == 0)
		active_collapsed.insert(i);
	}

	// Expand active collapsed paths to solids, creating any missing path objects
	//
	// NOTE:  We deliberately do NOT pass the supplied vs (if any) to these scene_obj/
	// gather_paths calls - user specified override settings should be applied only to
	// staged paths specified by the user.  Pre-existing geometry NOT specified by
	// those commands does not get those settings applied during redraw.
	std::unordered_set<size_t>::iterator sz_it;
	for (sz_it = active_collapsed.begin(); sz_it != active_collapsed.end(); sz_it++) {
	    std::vector<unsigned long long> cpath = ms_it->second[*sz_it];
	    mat_t m;
	    MAT_IDN(m);
	    dbis->get_path_matrix(m, cpath);
	    if (ms_it->first == 3 || ms_it->first == 5) {
		dbis->get_path_matrix(m, cpath);
		scene_obj(objs, ms_it->first, NULL, m, cpath, views, v);
		continue;
	    }
	    unsigned long long ihash = cpath[cpath.size() - 1];
	    cpath.pop_back();
	    gather_paths(objs, ihash, ms_it->first, v, NULL, m, NULL, cpath, views, &ret);
	}
	for (sz_it = draw_invalid_collapsed.begin(); sz_it != draw_invalid_collapsed.end(); sz_it++) {
	    std::vector<unsigned long long> &path = ms_it->second[*sz_it];
	    const auto hash = dbis->path_hash(path, 0);
	    struct bv_scene_obj *&entry = s_map[hash][ms_it->first];
	    if (entry)
		continue;

	    struct bv_scene_obj *s = bv_obj_get(v, BV_DB_OBJS);
	    dbis->print_path(&s->s_name, path);
	    s->s_v = v;
	    s->s_os->s_dmode = ms_it->first;
	    entry = s;
	    s_keys[hash] = path;
	    ret |= GED_DBISTATE_VIEW_CHANGE;
	}
    }

    // Expand (or queue, depending on settings) any staged paths.
    if (vs) {
	for (size_t i = 0; i < staged.size(); i++) {
	    std::vector<unsigned long long> cpath = staged[i];
	    // Validate this path - if the user has specified an invalid
	    // path, there's nothing else to do
	    if (!dbis->valid_hash_path(cpath))
		continue;
	    unsigned long long phash = dbis->path_hash(cpath, 0);
	    if (check_status(NULL, NULL, phash, cpath, false))
		continue;
	    mat_t m;
	    MAT_IDN(m);
	    dbis->get_path_matrix(m, cpath);
	    if ((vs->s_dmode == 3 || vs->s_dmode == 5)) {
		dbis->get_path_matrix(m, cpath);
		scene_obj(objs, vs->s_dmode, vs, m, cpath, views, v);
		continue;
	    }
	    unsigned long long ihash = cpath[cpath.size() - 1];
	    cpath.pop_back();
	    gather_paths(objs, ihash, vs->s_dmode, v, vs, m, NULL, cpath, views, &ret);
	}
    }
    // Staged paths are now added (as long as settings were supplied) - clear the queue
    staged.clear();

    // Do a preliminary autoview, unless suppressed, so any adaptive plotting
    // routines have a rough idea of the correct dimensions to use
    if (!no_autoview) {
	for (v_it = views.begin(); v_it != views.end(); v_it++) {
	    bv_autoview(*v_it, BV_AUTOVIEW_SCALE_DEFAULT, 0);
	}
    }

    // Update geometry.  draw_scene will avoid repeat creation of geometry
    // when s is not adaptive, but if s IS adaptive we need unique geometry
    // for each view even though the BViewState is shared - camera settings,
    // which are unique to each bview, may differ and adaptive geometry must
    // reflect that.
    //
    // Note that this is the ONLY situation where we must care about each
    // view individually for shared state - the above uses of the first view
    // work for the "top level" object used for adaptive cases, since shared
    // views will be using a shared object pool for anything other than their
    // view specific geometry sub-objects.
    for (v_it = views.begin(); v_it != views.end(); v_it++) {
	std::unordered_set<struct bv_scene_obj *>::iterator o_it;
	for (o_it = objs.begin(); o_it != objs.end(); o_it++) {
	    bv_log(3, "redraw %s[%s]", bu_vls_cstr(&((*(*o_it)).s_name)), bu_vls_cstr(&((*(*v_it)).gv_name)));
	    draw_scene(*o_it, *v_it);
	}
    }

    // We need to check if any drawn solids are selected.  If so, we need
    // to illuminate them.  This is what ensures that newly drawn solids
    // respect a previously selected set from the command line
    BSelectState *ss = dbis->find_selected_state(NULL);
    if (ss) {
	if (invalid_paths.size() || changed_paths.size()) {
	    ss->refresh();
	    ss->collapse();
	}
	if (ss->draw_sync())
	    ret |= GED_DBISTATE_VIEW_CHANGE;
    }
    // Now that we have the finalized geometry, do a finishing autoview,
    // unless suppressed
    if (!no_autoview) {
	for (v_it = views.begin(); v_it != views.end(); v_it++) {
	    bv_autoview(*v_it, BV_AUTOVIEW_SCALE_DEFAULT, 0);
	}
    }

    // Now that all path manipulations are finalized, update the
    // sets of drawn paths
    cache_collapsed();

    return ret;
}

void
BViewState::print_view_state(struct bu_vls *outvls)
{
    struct bu_vls *o = outvls;
    if (!o) {
	BU_GET(o, struct bu_vls);
	bu_vls_init(o);
    }

    bu_vls_printf(o, "Object count: %zd\n", s_keys.size());
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator k_it;
    for (k_it = s_keys.begin(); k_it != s_keys.end(); k_it++) {
	std::vector<unsigned long long> &path = k_it->second;
	struct bu_vls pstr = BU_VLS_INIT_ZERO;
	dbis->print_path(&pstr, path, 0, 1);
	bu_vls_printf(o, "%s\n", bu_vls_cstr(&pstr));
	bu_vls_free(&pstr);
    }

    if (o != outvls) {
	bu_vls_free(o);
	BU_PUT(o, struct bu_vls);
    }
}

// Added dps present their own challenge, in terms of whether or not to
// automatically draw them.  (I think this decision comes after the existing
// draw paths' removed/changed processing and the main .g reflecting maps are
// updated.)  The cases:
//
// 1.  Already part of a drawn invalid path - draw and expand, as path was
// drawn but is no longer invalid
//
// 2.  Already part of a non-drawn invalid path - do not draw (? - could see
// a case for either behavior here, if the user wants to see the instances
// of the newly enabled part... this may have to be a user option)
//
// 2.  Not part of any path, pre or post removed/changed draw states (i.e.
// a tops object) - draw




/* Handle selection status for various instances in the database */

static unsigned long long
dbi_definition_hash(DbiState *state, unsigned long long instance_hash)
{
    auto instance_it = state->i_map.find(instance_hash);
    return (instance_it == state->i_map.end()) ? instance_hash :
	instance_it->second;
}

BSelectState::BSelectState(DbiState *s)
{
    dbis = s;
}

bool
BSelectState::select_path(const char *path, bool update)
{
    if (!path)
	return false;

    std::vector<unsigned long long> path_hashes = dbis->digest_path(path);
    if (!path_hashes.size())
	return false;

    bool ret = select_hpath(path_hashes);
    if (update)
	characterize();
    return ret;
}

bool
BSelectState::select_hpath(std::vector<unsigned long long> &hpath)
{
    if (!hpath.size())
	return false;

    // If we're already selected, nothing to do
    unsigned long long shash = dbis->path_hash(hpath, 0);
    if (selected.find(shash) != selected.end())
	return true;

    // Validate that the specified path is current in the database.
    for (size_t i = 1; i < hpath.size(); i++) {
	unsigned long long phash = hpath[i-1];
	unsigned long long chash = hpath[i];
	phash = dbi_definition_hash(dbis, phash);
	if (dbis->p_c.find(phash) == dbis->p_c.end())
	    return false;
	if (dbis->p_c[phash].find(chash) == dbis->p_c[phash].end())
	    return false;
    }

    // If we're going to select this path, we need to clear out conflicting
    // paths.  We deliberately don't allow selection of multiple levels of
    // a single path, to avoid unexpected and unintuitive behaviors.  This
    // means we have to clear any selection that is either a superset of this
    // path or a child of it.
    std::vector<unsigned long long> pitems = hpath;
    pitems.pop_back();
    while (pitems.size()) {
	unsigned long long phash = dbis->path_hash(pitems, 0);
	selected.erase(phash);
	active_paths.erase(phash);
	pitems.pop_back();
    }
    // Clear any active children of the selected path
    pitems = hpath;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    unsigned long long child_parent = dbi_definition_hash(dbis,
	pitems[pitems.size() - 1]);
    pc_it = dbis->p_c.find(child_parent);
    if (pc_it != dbis->p_c.end()) {
	std::unordered_set<unsigned long long>::iterator c_it;
	for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
	    clear_paths(*c_it, pitems);
    }

    // Add to selected set
    selected[shash] = hpath;

    // Note - with this lower level function, it is the caller's responsibility
    // to call characterize to populate the path relationships - we deliberately
    // do not do it here, so an application can do the work once per cycle
    // rather than being forced to do it per path.

    return true;
}

bool
BSelectState::deselect_path(const char *path, bool update)
{
    if (!path)
	return false;

    std::vector<unsigned long long> path_hashes = dbis->digest_path(path);
    if (!path_hashes.size())
	return false;

    bool ret = deselect_hpath(path_hashes);
    if (update)
	characterize();
    return ret;
}

bool
BSelectState::deselect_hpath(std::vector<unsigned long long> &hpath)
{
    if (!hpath.size())
	return false;

    // For higher level paths, need to clear the illuminated solids
    // below this path (if any)
    std::vector<unsigned long long> pitems = hpath;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    unsigned long long child_parent = dbi_definition_hash(dbis,
	pitems[pitems.size() - 1]);
    pc_it = dbis->p_c.find(child_parent);
    if (pc_it != dbis->p_c.end()) {
	std::unordered_set<unsigned long long>::iterator c_it;
	for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
	    clear_paths(*c_it, pitems);
    }

    // Clear the selection itself
    unsigned long long phash = dbis->path_hash(hpath, 0);
    selected.erase(phash);
    active_paths.erase(phash);
    return true;

    // Note - with this lower level function, it is the caller's responsibility
    // to call characterize to populate the path relationships - we deliberately
    // do not do it here, so an application can do the work once per cycle
    // rather than being forced to do it per path.
}

bool
BSelectState::is_selected(unsigned long long hpath)
{
    if (!hpath)
	return false;

    if (selected.find(hpath) == selected.end())
	return false;

    return true;
}

bool
BSelectState::is_active(unsigned long long phash)
{
    if (!phash)
	return false;

    if (active_paths.find(phash) == active_paths.end())
	return false;

    return true;
}

bool
BSelectState::is_active_parent(unsigned long long phash)
{
    if (!phash)
	return false;

    if (active_parents.find(phash) == active_parents.end())
	return false;

    return true;
}

bool
BSelectState::is_parent_obj(unsigned long long hash)
{
    if (is_immediate_parent_obj(hash) || is_grand_parent_obj(hash))
	return true;

    return false;
}

bool
BSelectState::is_immediate_parent_obj(unsigned long long hash)
{
    if (!hash)
	return false;

    if (immediate_parents.find(hash) == immediate_parents.end())
	return false;

    return true;
}

bool
BSelectState::is_grand_parent_obj(unsigned long long hash)
{

    if (!hash)
	return false;

    if (grand_parents.find(hash) == grand_parents.end())
	return false;

    return true;
}

void
BSelectState::clear()
{
    selected.clear();
    active_paths.clear();
    characterize();
}

std::vector<std::string>
BSelectState::list_selected_paths()
{
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator s_it;
    std::vector<std::string> ret;
    struct bu_vls vpath = BU_VLS_INIT_ZERO;
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	dbis->print_path(&vpath, s_it->second);
	ret.push_back(std::string(bu_vls_cstr(&vpath)));
    }
    bu_vls_free(&vpath);
    std::sort(ret.begin(), ret.end(), &alphanum_cmp);
    return ret;
}

void
BSelectState::add_paths(
	unsigned long long c_hash,
	std::vector<unsigned long long> &path_hashes
	)
{
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    pc_it = dbis->p_c.find(dbi_definition_hash(dbis, c_hash));

    path_hashes.push_back(c_hash);
    unsigned long long phash = dbis->path_hash(path_hashes, 0);
    active_paths.insert(phash);

    if (!path_addition_cyclic(path_hashes)) {
	/* Not cyclic - keep going */
	if (pc_it != dbis->p_c.end()) {
	    std::unordered_set<unsigned long long>::iterator c_it;
	    for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
		add_paths(*c_it, path_hashes);
	}
    }

    /* Done with branch - restore path */
    path_hashes.pop_back();
}

void
BSelectState::clear_paths(
	unsigned long long c_hash,
	std::vector<unsigned long long> &path_hashes
	)
{
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    pc_it = dbis->p_c.find(dbi_definition_hash(dbis, c_hash));
    path_hashes.push_back(c_hash);

    unsigned long long phash = dbis->path_hash(path_hashes, 0);
    selected.erase(phash);
    active_paths.erase(phash);

    if (!path_addition_cyclic(path_hashes)) {
	/* Not cyclic - keep going */
	if (pc_it != dbis->p_c.end()) {
	    std::unordered_set<unsigned long long>::iterator c_it;
	    for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
		clear_paths(*c_it, path_hashes);
	}
    }

    /* Done with branch - restore path */
    path_hashes.pop_back();
}

void
BSelectState::expand_paths(
	std::vector<std::vector<unsigned long long>> &out_paths,
	unsigned long long c_hash,
	std::vector<unsigned long long> &path_hashes
	)
{
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    pc_it = dbis->p_c.find(dbi_definition_hash(dbis, c_hash));

    path_hashes.push_back(c_hash);

    if (!path_addition_cyclic(path_hashes)) {
	/* Not cyclic - keep going */
	if (pc_it != dbis->p_c.end()) {
	    std::unordered_set<unsigned long long>::iterator c_it;
	    for (c_it = pc_it->second.begin(); c_it != pc_it->second.end(); c_it++)
		expand_paths(out_paths, *c_it, path_hashes);
	} else {
	    out_paths.push_back(path_hashes);
	}
    } else {
	out_paths.push_back(path_hashes);
    }

    /* Done with branch - restore path */
    path_hashes.pop_back();
}

void
BSelectState::expand()
{
    // Given the current selection set, expand all the paths to
    // their leaf solids and report those paths
    std::vector<std::vector<unsigned long long>> out_paths;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator s_it;
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	std::vector<unsigned long long> seed_hashes = s_it->second;
	unsigned long long shash = seed_hashes[seed_hashes.size() - 1];
	seed_hashes.pop_back();
	expand_paths(out_paths, shash, seed_hashes);
    }

    // Update selected.
    selected.clear();
    for (size_t i = 0; i < out_paths.size(); i++) {
	unsigned long long phash = dbis->path_hash(out_paths[i], 0);
	selected[phash] = out_paths[i];
    }

    characterize();
}

void
BSelectState::collapse()
{
    std::vector<std::vector<unsigned long long>> collapsed;
    std::map<size_t, std::unordered_set<unsigned long long>> depth_groups;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator s_it;
    std::unordered_set<unsigned long long>::iterator u_it;

    // Group paths of the same depth.  Depth == 1 paths are already
    // top level objects and need no further processing.
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	if (s_it->second.size() == 1) {
	    collapsed.emplace_back(1, s_it->second.front());
	} else {
	    depth_groups[s_it->second.size()].insert(s_it->first);
	}
    }

    // Whittle down the mode depth groups until we find not-fully-drawn
    // parents - when we find that, the children constitute non-collapsible
    // paths based on what's drawn in this mode
    while (depth_groups.size()) {
	size_t plen = depth_groups.rbegin()->first;
	if (plen == 1)
	    break;
	std::unordered_set<unsigned long long> &pckeys = depth_groups.rbegin()->second;

	// For a given depth, group the paths by parent path.  This results
	// in path sub-groups which will define for us how "fully drawn"
	// that particular parent comb instance is.
	std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>> grouped_pckeys;
	std::unordered_map<unsigned long long, unsigned long long> pcomb;
	for (u_it = pckeys.begin(); u_it != pckeys.end(); u_it++) {
	    std::vector<unsigned long long> &pc_path = selected[*u_it];
	    unsigned long long ppathhash = dbis->path_hash(pc_path, plen - 1);
	    grouped_pckeys[ppathhash].insert(*u_it);
	    pcomb[ppathhash] = pc_path[plen-2];
	}

	// For each parent/child grouping, compare it against the .g ground
	// truth set.  If they match, fully drawn and we promote the path to
	// the parent depth.  If not, the paths do not collapse further and are
	// added to drawn paths.
	std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pg_it;
	for (pg_it = grouped_pckeys.begin(); pg_it != grouped_pckeys.end(); pg_it++) {

	    // As above, use the full path from selected, but this time
	    // we're collecting the children.  This is the set we need to compare
	    // against the .g ground truth to determine fully or partially drawn.
	    std::unordered_set<unsigned long long> g_children;
	    std::unordered_set<unsigned long long> &g_pckeys = pg_it->second;
	    for (u_it = g_pckeys.begin(); u_it != g_pckeys.end(); u_it++) {
		std::vector<unsigned long long> &pc_path = selected[*u_it];
		g_children.insert(pc_path[plen-1]);
	    }

	    // Do the check against the .g comb children info - the "ground truth"
	    // that defines what must be present for a fully drawn comb
	    bool is_fully_selected = true;
	    unsigned long long definition_hash = dbi_definition_hash(dbis,
		pcomb[pg_it->first]);
	    std::unordered_set<unsigned long long> &ground_truth =
		dbis->p_c[definition_hash];
	    for (u_it = ground_truth.begin(); u_it != ground_truth.end(); u_it++) {
		if (g_children.find(*u_it) == g_children.end()) {
		    is_fully_selected = false;
		    break;
		}
	    }

	    if (is_fully_selected) {
		// If fully selected, depth_groups[plen-1] gets the first path in
		// g_pckeys.  The path is longer than that depth, but contains
		// all the necessary information and using that approach avoids
		// the need to duplicate paths.
		depth_groups[plen - 1].insert(*g_pckeys.begin());
	    } else {
		// No further collapsing - add to final.  We must make trimmed
		// versions of the paths in case this depth holds promoted
		// paths from deeper levels, since we are duplicating the full
		// path contents.
		for (u_it = g_pckeys.begin(); u_it != g_pckeys.end(); u_it++) {
		    std::vector<unsigned long long> trimmed = selected[*u_it];
		    trimmed.resize(plen);
		    collapsed.push_back(trimmed);
		}
	    }
	}

	// Done with this depth
	depth_groups.erase(plen);
    }

    // If we collapsed all the way to top level objects, make sure to add them
    // if they are still valid entries.  If a toplevel entry is invalid, there
    // is no parent comb to refer to it as an "invalid" object and it can no
    // longer be drawn.
    if (depth_groups.find(1) != depth_groups.end()) {
	std::unordered_set<unsigned long long> &pckeys = depth_groups.rbegin()->second;
	for (u_it = pckeys.begin(); u_it != pckeys.end(); u_it++) {
	    std::vector<unsigned long long> trimmed = selected[*u_it];
	    trimmed.resize(1);
	    collapsed.push_back(trimmed);
	}
    }

    selected.clear();
    for (size_t i = 0; i < collapsed.size(); i++) {
	unsigned long long phash = dbis->path_hash(collapsed[i], 0);
	selected[phash] = collapsed[i];
    }

    characterize();
}

void
BSelectState::characterize()
{
    //bu_log("BSelectState::characterize\n");
    active_parents.clear();
    immediate_parents.clear();
    grand_parents.clear();

    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator s_it;
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	std::vector<unsigned long long> seed_hashes = s_it->second;
	unsigned long long shash = seed_hashes[seed_hashes.size() - 1];
	seed_hashes.pop_back();
	add_paths(shash, seed_hashes);

	// Stash the parent paths above this specific selection
	std::vector<unsigned long long> pitems = s_it->second;
	size_t c = s_it->second.size() - 1;
	while (c > 0) {
	    pitems.pop_back();
	    unsigned long long pphash = dbis->path_hash(s_it->second, c);
	    active_parents.insert(pphash);
	    c--;
	}
    }

    // Now, characterizing related objects.  This is not just the immediate
    // path parents - anything above the selected object is impacted.

    // Because we don't want to keep iterating over p_c, make a reverse map of children
    // to parents
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>> reverse_map;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator pc_it;
    for (pc_it = dbis->p_c.begin(); pc_it != dbis->p_c.end(); pc_it++) {
	std::unordered_set<unsigned long long>::iterator sc_it;
	for (sc_it = pc_it->second.begin(); sc_it != pc_it->second.end(); sc_it++) {
	    reverse_map[*sc_it].insert(pc_it->first);
	}
    }

    // Find the leaf children - they're the seeds
    std::unordered_set<unsigned long long> active_children;
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	active_children.insert(s_it->second[s_it->second.size()-1]);
    }

    // Find the immediate parents - they can be highlighted differently
    std::unordered_set<unsigned long long>::iterator c_it, p_it;
    std::unordered_map<unsigned long long, std::unordered_set<unsigned long long>>::iterator r_it;
    for (c_it = active_children.begin(); c_it != active_children.end(); c_it++) {
	r_it = reverse_map.find(*c_it);
	if (r_it == reverse_map.end())
	    continue;
	for (p_it = r_it->second.begin(); p_it != r_it->second.end(); p_it++)
	    immediate_parents.insert(*p_it);
    }

    // Work our way up from the immediate parents - we want the higher levels to
    // be known as active so they may indicate that active selections can be found
    // below
    std::queue<unsigned long long> gqueue;
    for (p_it = immediate_parents.begin(); p_it != immediate_parents.end(); p_it++) {
	gqueue.push(*p_it);
    }
    while (!gqueue.empty()) {
	unsigned long long obj = gqueue.front();
	gqueue.pop();
	r_it = reverse_map.find(obj);
	if (r_it == reverse_map.end())
	    continue;
	for (p_it = r_it->second.begin(); p_it != r_it->second.end(); p_it++) {
	    gqueue.push(*p_it);
	    grand_parents.insert(*p_it);
	}
    }
}

void
BSelectState::refresh()
{
    // If the database may have changed, we need to revalidate selected
    // paths are still current, and regenerate the active_paths set.
    active_paths.clear();

    // Unlike drawing, nothing fancy here - if a selected path is invalid,
    // it's gone.
    std::vector<unsigned long long> to_clear;
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator s_it;
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	std::vector<unsigned long long> &cpath = s_it->second;
	for (size_t i = 1; i < cpath.size(); i++) {
	    unsigned long long phash = cpath[i-1];
	    unsigned long long chash = cpath[i];
	    phash = dbi_definition_hash(dbis, phash);
	    if (dbis->p_c.find(phash) == dbis->p_c.end()) {
		to_clear.push_back(s_it->first);
		continue;
	    }
	    if (dbis->p_c[phash].find(chash) == dbis->p_c[phash].end()) {
		to_clear.push_back(s_it->first);
		continue;
	    }
	}
    }

    // Erase invalid paths
    for (size_t i = 0; i < to_clear.size(); i++) {
	selected.erase(to_clear[i]);
    }

    // For all surviving selections, generate paths
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	std::vector<unsigned long long> seed_hashes = s_it->second;
	unsigned long long shash = seed_hashes[seed_hashes.size() - 1];
	seed_hashes.pop_back();
	add_paths(shash, seed_hashes);
    }
}

bool
BSelectState::draw_sync()
{
    return dbis->selection_sync(&active_paths);
}


bool
BViewState::sync_illumination(
    const std::unordered_set<unsigned long long> &active_paths)
{
    bool changed = false;
    for (auto &path_entry : s_map) {
	char ill_state = active_paths.find(path_entry.first) !=
	    active_paths.end() ? UP : DOWN;
	for (auto &mode_entry : path_entry.second) {
	    if (bv_illum_obj(mode_entry.second, ill_state))
		changed = true;
	}
    }
    return changed;
}

unsigned long long
BSelectState::state_hash()
{
    std::unordered_map<unsigned long long, std::vector<unsigned long long>>::iterator s_it;
    struct bu_data_hash_state *s = bu_data_hash_create();
    if (!s)
	return 0;
    for (s_it = selected.begin(); s_it != selected.end(); s_it++) {
	bu_data_hash_update(s, &s_it->first, sizeof(unsigned long long));
    }
    unsigned long long hval = bu_data_hash_val(s);
    bu_data_hash_destroy(s);
    return hval;
}

/** @} */
// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
