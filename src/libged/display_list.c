/*                  D I S P L A Y _ L I S T . C
 * BRL-CAD
 *
 * Copyright (c) 2008-2026 United States Government as represented by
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
/** @file libged/display_list.c
 *
 * Collect display list manipulation logic here as it is refactored.
 *
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>

#include "bu/hash.h"
#include "bu/ptbl.h"
#include "bu/str.h"
#include "bu/color.h"
#include "bv/plot3.h"
#include "bg/clip.h"

#include "ged.h"
#include "./ged_private.h"

#define FIRST_SOLID(_sp)      ((_sp)->s_fullpath.fp_names[0])


/* defined in draw_calc.cpp */
extern fastf_t brep_est_avg_curve_len(struct rt_brep_internal *bi);
extern void createDListSolid(struct bv_scene_obj *sp);

static void
dl_free_scene_data(struct bv_scene_obj *sp)
{
    struct ged_bv_data *data = (struct ged_bv_data *)sp->s_u_data;
    db_free_full_path(&data->s_fullpath);
    BU_PUT(data, struct ged_bv_data);
    sp->s_u_data = NULL;
}

struct bv_scene_obj *
_ged_dl_get_scene_obj(struct bview *v)
{
    struct bv_scene_obj *sp = bv_obj_get(v, BV_DB_OBJS);
    if (!sp)
	return NULL;

    struct ged_bv_data *data;
    BU_GET(data, struct ged_bv_data);
    db_full_path_init(&data->s_fullpath);
    sp->s_u_data = data;
    sp->s_free_callback = dl_free_scene_data;
    /* Legacy plot producers allocate their vectors from librt's pool. */
    sp->vlfree = &rt_vlfree;
    return sp;
}

static struct display_list *
dl_add_to_display(struct bu_list *hdlp, struct db_i *dbip,
		  const char *name, int check_existing, struct display_list *known_existing,
		  int *created)
{
    struct directory *dp = NULL;
    struct display_list *gdlp = NULL;
    const char *cp = NULL;
    int found_namepath = 0;
    struct db_full_path namepath;

    if (created)
	*created = 0;

    cp = strrchr(name, '/');
    if (!cp)
        cp = (char *)name;
    else
        ++cp;

    if ((dp = db_lookup(dbip, cp, LOOKUP_NOISY)) == RT_DIR_NULL) {
        gdlp = GED_DISPLAY_LIST_NULL;
        goto end;
    }

    if (known_existing) {
	gdlp = known_existing;
	goto end;
    }

    if (check_existing && db_string_to_path(&namepath, dbip, name) == 0)
        found_namepath = 1;

    /* Make sure name is not already in the list */
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (check_existing && BU_LIST_NOT_HEAD(gdlp, hdlp)) {
        if (BU_STR_EQUAL(name, bu_vls_addr(&gdlp->dl_path)))
            goto end;

	if (found_namepath) {
            struct db_full_path gdlpath;

            if (db_string_to_path(&gdlpath, dbip, bu_vls_addr(&gdlp->dl_path)) == 0) {
                if (db_full_path_match_top(&gdlpath, &namepath)) {
                    db_free_full_path(&gdlpath);
                    goto end;
                }

                db_free_full_path(&gdlpath);
            }
        }

        gdlp = BU_LIST_PNEXT(display_list, gdlp);
    }

    BU_ALLOC(gdlp, struct display_list);
    BU_LIST_INIT(&gdlp->l);
    BU_LIST_INSERT(hdlp, &gdlp->l);
    BU_LIST_INIT(&gdlp->dl_head_scene_obj);
    gdlp->dl_dp = (void *)dp;
    bu_vls_init(&gdlp->dl_path);
    bu_vls_printf(&gdlp->dl_path, "%s", name);
    if (created)
	*created = 1;

end:
    if (found_namepath)
        db_free_full_path(&namepath);

    return gdlp;
}


struct display_list *
dl_addToDisplay(struct bu_list *hdlp, struct db_i *dbip, const char *name)
{
    return dl_add_to_display(hdlp, dbip, name, 1, NULL, NULL);
}


struct display_list *
_ged_dl_addToDisplay(struct ged *gedp, const char *name)
{
    int created = 0;
    struct display_list *ancestor = NULL;
    int indexed = _ged_dl_path_lookup(gedp, name, &ancestor, NULL);
    struct display_list *gdlp = dl_add_to_display(
	gedp->i->ged_gdp->gd_headDisplay, gedp->dbip, name,
	!indexed, ancestor, &created);

    if (gdlp && created)
	_ged_dl_path_insert(gedp, bu_vls_cstr(&gdlp->dl_path), gdlp);
    return gdlp;
}


void
headsolid_split(struct ged *gedp, struct bv_scene_obj *sp, int newlen)
{
    size_t savelen;
    struct display_list *new_gdlp;
    char *pathname;

    if (!sp->s_u_data)
	return;
    struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;

    savelen = bdata->s_fullpath.fp_len;
    bdata->s_fullpath.fp_len = newlen;
    pathname = db_path_to_string(&bdata->s_fullpath);
    bdata->s_fullpath.fp_len = savelen;

    new_gdlp = _ged_dl_addToDisplay(gedp, pathname);
    bu_free((void *)pathname, "headsolid_split pathname");

    BU_LIST_DEQUEUE(&sp->l);
    BU_LIST_INSERT(&new_gdlp->dl_head_scene_obj, &sp->l);
}


int
headsolid_splitGDL(struct ged *gedp, struct display_list *gdlp, struct db_full_path *path)
{
    struct bv_scene_obj *sp;
    struct bv_scene_obj *nsp;
    size_t newlen = path->fp_len + 1;

    if (BU_LIST_IS_EMPTY(&gdlp->dl_head_scene_obj)) return 0;

    _ged_dl_scene_path_invalidate(gedp, gdlp);

    if (newlen < 3) {
	while (BU_LIST_WHILE(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    headsolid_split(gedp, sp, newlen);
	}
    } else {
	sp = BU_LIST_NEXT(bv_scene_obj, &gdlp->dl_head_scene_obj);
	while (BU_LIST_NOT_HEAD(sp, &gdlp->dl_head_scene_obj)) {
	    nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
	    if (!sp->s_u_data) {
		sp = nsp;
		continue;
	    }
	    struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;
	    if (db_full_path_match_top(path, &bdata->s_fullpath)) {
		headsolid_split(gedp, sp, newlen);
	    }
	    sp = nsp;
	}

	--path->fp_len;
	headsolid_splitGDL(gedp, gdlp, path);
	++path->fp_len;
    }

    return 1;
}


int
dl_bounding_sph(struct bu_list *hdlp, vect_t *min, vect_t *max, int pflag)
{
    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct bv_scene_obj *sp;
    vect_t minus, plus;
    int is_empty = 1;

    VSETALL((*min),  INFINITY);
    VSETALL((*max), -INFINITY);

    /* calculate the bounding for of all solids being displayed */
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	for (BU_LIST_FOR(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    if (!sp->s_u_data)
		continue;
	    struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;
	    /* Skip pseudo-solids unless pflag is set */
	    if (!pflag &&
		bdata->s_fullpath.fp_names != (struct directory **)0 &&
		bdata->s_fullpath.fp_names[0] != (struct directory *)0 &&
		bdata->s_fullpath.fp_names[0]->d_addr == RT_DIR_PHONY_ADDR)
		continue;

	    minus[X] = sp->s_center[X] - sp->s_size;
	    minus[Y] = sp->s_center[Y] - sp->s_size;
	    minus[Z] = sp->s_center[Z] - sp->s_size;
	    VMIN((*min), minus);
	    plus[X] = sp->s_center[X] + sp->s_size;
	    plus[Y] = sp->s_center[Y] + sp->s_size;
	    plus[Z] = sp->s_center[Z] + sp->s_size;
	    VMAX((*max), plus);

	    is_empty = 0;
	}

	gdlp = next_gdlp;
    }

    return is_empty;
}


static void
erase_scene_obj(struct ged *gedp, struct display_list *gdlp,
		struct bv_scene_obj *sp)
{
    ged_destroy_vlist_cb(gedp, sp->s_dlist, 1);
    BU_LIST_DEQUEUE(&sp->l);
    _ged_dl_scene_path_remove(gedp, gdlp, sp);
    bv_obj_put(sp);
}


/*
 * Erase/remove the display list item from headDisplay if path matches the
 * list item path.
 */
void
dl_erasePathFromDisplay(struct ged *gedp, const char *path, int allow_split)
{
    struct bu_list *hdlp = gedp->i->ged_gdp->gd_headDisplay;
    struct db_i *dbip = gedp->dbip;
    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct display_list *last_gdlp;
    struct bv_scene_obj *sp;
    struct db_full_path subpath;
    struct display_list *indexed_gdlp = NULL;
    struct bu_ptbl scene_matches = BU_PTBL_INIT_ZERO;
    int exact = 0;
    int found_subpath;
    int have_scene_index = 0;

    if (db_string_to_path(&subpath, dbip, path) == 0)
	found_subpath = 1;
    else
	found_subpath = 0;

    if (_ged_dl_path_lookup(gedp, path, &indexed_gdlp, &exact) && exact) {
	_dl_freeDisplayListItem(gedp, indexed_gdlp);
	if (found_subpath)
	    db_free_full_path(&subpath);
	return;
    }

    if (!_ged_dl_path_has_related(gedp, path)) {
	if (found_subpath)
	    db_free_full_path(&subpath);
	return;
    }

    if (indexed_gdlp && found_subpath) {
	bu_ptbl_init(&scene_matches, 8, "display scene path matches");
	have_scene_index = _ged_dl_scene_path_matches(gedp,
	    indexed_gdlp, &subpath, &scene_matches);
    }

    if (indexed_gdlp) {
	gdlp = indexed_gdlp;
	last_gdlp = indexed_gdlp;
    } else {
	gdlp = BU_LIST_NEXT(display_list, hdlp);
	last_gdlp = BU_LIST_LAST(display_list, hdlp);
    }
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	if (BU_STR_EQUAL(path, bu_vls_addr(&gdlp->dl_path))) {
	    _dl_freeDisplayListItem(gedp, gdlp);
	    break;
	} else if (found_subpath) {
	    int need_split = 0;
	    struct bv_scene_obj *nsp;

	    if (have_scene_index && gdlp == indexed_gdlp) {
		for (size_t i = 0; i < BU_PTBL_LEN(&scene_matches); i++) {
		    sp = (struct bv_scene_obj *)
			BU_PTBL_GET(&scene_matches, i);
		    erase_scene_obj(gedp, gdlp, sp);
		    need_split = 1;
		}
	    } else {
		_ged_dl_scene_path_invalidate(gedp, gdlp);
		sp = BU_LIST_NEXT(bv_scene_obj,
		    &gdlp->dl_head_scene_obj);
		while (BU_LIST_NOT_HEAD(sp,
			&gdlp->dl_head_scene_obj)) {
		    nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
		    if (!sp->s_u_data) {
			sp = nsp;
			continue;
		    }
		    struct ged_bv_data *bdata =
			(struct ged_bv_data *)sp->s_u_data;

		    if (db_full_path_match_top(&subpath,
			    &bdata->s_fullpath)) {
			erase_scene_obj(gedp, gdlp, sp);
			need_split = 1;
		    }

		    sp = nsp;
		}
	    }

	    if (BU_LIST_IS_EMPTY(&gdlp->dl_head_scene_obj)) {
		BU_LIST_DEQUEUE(&gdlp->l);
		_ged_dl_path_remove(gedp, bu_vls_cstr(&gdlp->dl_path));
		_ged_dl_scene_path_invalidate(gedp, gdlp);
		bu_vls_free(&gdlp->dl_path);
		BU_FREE(gdlp, struct display_list);
	    } else if (allow_split && need_split) {
		BU_LIST_DEQUEUE(&gdlp->l);

		_ged_dl_path_remove(gedp, bu_vls_cstr(&gdlp->dl_path));
		_ged_dl_scene_path_invalidate(gedp, gdlp);

		--subpath.fp_len;
		(void)headsolid_splitGDL(gedp, gdlp, &subpath);
		++subpath.fp_len;

		/* Free up the display list */
		bu_vls_free(&gdlp->dl_path);
		BU_FREE(gdlp, struct display_list);
	    }
	}

	if (gdlp == last_gdlp)
	    gdlp = (struct display_list *)hdlp;
	else
	    gdlp = next_gdlp;
    }

    if (indexed_gdlp && found_subpath)
	bu_ptbl_free(&scene_matches);
    if (found_subpath)
	db_free_full_path(&subpath);
}


void
_ged_erase_legacy_overlap_plot(struct ged *gedp)
{
    /* _ged_cvt_vlblock_to_solids appends the yellow RGB value to its root
     * name.  Check for its phony directory entry so identically named user
     * geometry is not erased. */
    const char *overlap_plot = "OVERLAPSffff00";
    struct directory *dp;

    if (!gedp || !gedp->dbip)
	return;

    dp = db_lookup(gedp->dbip, overlap_plot, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL || dp->d_addr != RT_DIR_PHONY_ADDR)
	return;

    dl_erasePathFromDisplay(gedp, overlap_plot, 0);
}


static void
eraseAllSubpathsFromSolidList(struct ged *gedp, struct display_list *gdlp,
			      struct db_full_path *subpath,
			      const int skip_first)
{
    struct bv_scene_obj *sp;
    struct bv_scene_obj *nsp;

    _ged_dl_scene_path_invalidate(gedp, gdlp);
    sp = BU_LIST_NEXT(bv_scene_obj, &gdlp->dl_head_scene_obj);
    while (BU_LIST_NOT_HEAD(sp, &gdlp->dl_head_scene_obj)) {
	nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
	if (!sp->s_u_data) {
	    sp = nsp;
	    continue;
	}
	struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;
	if (db_full_path_subset(&bdata->s_fullpath, subpath, skip_first)) {
	    erase_scene_obj(gedp, gdlp, sp);
	}
	sp = nsp;
    }
}


/*
 * Erase/remove display list item from headDisplay if name is found anywhere along item's path with
 * the exception that the first path element is skipped if skip_first is true.
 *
 * Note - name is not expected to contain path separators.
 *
 */
void
_dl_eraseAllNamesFromDisplay(struct ged *gedp,  const char *name, const int skip_first)
{
    struct bu_list *hdlp = gedp->i->ged_gdp->gd_headDisplay;
    struct db_i *dbip = gedp->dbip;
    struct display_list *gdlp;
    struct display_list *next_gdlp;

    _ged_dl_path_sync(gedp);
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	char *dup_path;
	char *tok;
	int first = 1;
	int found = 0;

	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	dup_path = bu_strdup(bu_vls_addr(&gdlp->dl_path));
	tok = strtok(dup_path, "/");
	while (tok) {
	    if (first) {
		first = 0;

		if (skip_first) {
		    tok = strtok((char *)NULL, "/");
		    continue;
		}
	    }

	    if (BU_STR_EQUAL(tok, name)) {
		_dl_freeDisplayListItem(gedp, gdlp);
		found = 1;

		break;
	    }

	    tok = strtok((char *)NULL, "/");
	}

	/* Look for name in solids list */
	if (!found) {
	    struct db_full_path subpath;

	    if (db_string_to_path(&subpath, dbip, name) == 0) {
		eraseAllSubpathsFromSolidList(gedp, gdlp, &subpath, skip_first);
		db_free_full_path(&subpath);
	    }
	}

	bu_free((void *)dup_path, "dup_path");
	gdlp = next_gdlp;
    }
}


int
_dl_eraseFirstSubpath(struct ged *gedp,
		      struct display_list *gdlp,
		      struct db_full_path *subpath,
		      const int skip_first)
{
    struct bv_scene_obj *sp;
    struct bv_scene_obj *nsp;
    struct db_full_path dup_path;

    db_full_path_init(&dup_path);
    _ged_dl_scene_path_invalidate(gedp, gdlp);

    sp = BU_LIST_NEXT(bv_scene_obj, &gdlp->dl_head_scene_obj);
    while (BU_LIST_NOT_HEAD(sp, &gdlp->dl_head_scene_obj)) {
	nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
	if (!sp->s_u_data) {
	    sp = nsp;
	    continue;
	}
	struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;

	if (db_full_path_subset(&bdata->s_fullpath, subpath, skip_first)) {
	    int ret;
	    size_t full_len = bdata->s_fullpath.fp_len;

	    ged_destroy_vlist_cb(gedp, sp->s_dlist, 1);

	    bdata->s_fullpath.fp_len = full_len - 1;
	    db_dup_full_path(&dup_path, &bdata->s_fullpath);
	    bdata->s_fullpath.fp_len = full_len;
	    BU_LIST_DEQUEUE(&sp->l);
	    _ged_dl_scene_path_remove(gedp, gdlp, sp);
	    bv_obj_put(sp);

	    BU_LIST_DEQUEUE(&gdlp->l);

	    _ged_dl_path_remove(gedp, bu_vls_cstr(&gdlp->dl_path));

	    ret = headsolid_splitGDL(gedp, gdlp, &dup_path);

	    db_free_full_path(&dup_path);

	    /* Free up the display list */
	    bu_vls_free(&gdlp->dl_path);
	    BU_FREE(gdlp, struct display_list);

	    return ret;
	}
	sp = nsp;
    }

    return 0;
}


/*
 * Erase/remove display list item from headDisplay if path is a subset of item's path.
 */
void
_dl_eraseAllPathsFromDisplay(struct ged *gedp, const char *path, const int skip_first)
{
    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct db_full_path fullpath, subpath;
    struct bu_list *hdlp = gedp->i->ged_gdp->gd_headDisplay;
    struct db_i *dbip = gedp->dbip;

    _ged_dl_path_sync(gedp);
    if (db_string_to_path(&subpath, dbip, path) == 0) {
	gdlp = BU_LIST_NEXT(display_list, hdlp);

	// Zero out the worked flag so we can tell which scene
	// objects have been processed.
	while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	    gdlp->dl_wflag = 0;
	    gdlp = BU_LIST_PNEXT(display_list, gdlp);
	}

	gdlp = BU_LIST_NEXT(display_list, hdlp);
	while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	    next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	    /* This display list has already been visited. */
	    if (gdlp->dl_wflag) {
		gdlp = next_gdlp;
		continue;
	    }

	    /* Mark as being visited. */
	    gdlp->dl_wflag = 1;

	    if (db_string_to_path(&fullpath, dbip, bu_vls_addr(&gdlp->dl_path)) == 0) {
		if (db_full_path_subset(&fullpath, &subpath, skip_first)) {
		    _dl_freeDisplayListItem(gedp, gdlp);
		} else if (_dl_eraseFirstSubpath(gedp, gdlp, &subpath, skip_first)) {
		    gdlp = BU_LIST_NEXT(display_list, hdlp);
		    db_free_full_path(&fullpath);
		    continue;
		}

		db_free_full_path(&fullpath);
	    }

	    gdlp = next_gdlp;
	}

	db_free_full_path(&subpath);
    }
}


void
_dl_freeDisplayListItem (struct ged *gedp, struct display_list *gdlp)
{
    struct db_i *dbip = gedp->dbip;
    struct bv_scene_obj *sp;
    struct directory *dp;

    if (gedp->ged_destroy_vlist_callback != GED_DESTROY_VLIST_FUNC_NULL) {

	/* We can't assume the display lists are contiguous */
	for (BU_LIST_FOR(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    ged_destroy_vlist_cb(gedp, sp->s_dlist, 1);
	}
    }

    /* Free up the solids list associated with this display list */
    while (BU_LIST_WHILE(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	if (sp->s_u_data) {
	    struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;
	    dp = FIRST_SOLID(bdata);
	    RT_CK_DIR(dp);
	    if (dp->d_addr == RT_DIR_PHONY_ADDR)
		(void)db_dirdelete(dbip, dp);
	}

	BU_LIST_DEQUEUE(&sp->l);
	bv_obj_put(sp);
    }

    /* Free up the display list */
    BU_LIST_DEQUEUE(&gdlp->l);
    _ged_dl_path_remove(gedp, bu_vls_cstr(&gdlp->dl_path));
    _ged_dl_scene_path_invalidate(gedp, gdlp);
    bu_vls_free(&gdlp->dl_path);
    BU_FREE(gdlp, struct display_list);
}


/*
 * Erase display list entries and scene objects referencing dp by
 * directory pointer.
 * Returns 1 if any display state was erased, 0 otherwise.
 */
int
dl_eraseDirFromDisplay(struct ged *gedp, const struct directory *dp)
{
    struct bu_list *hdlp;
    struct display_list *gdlp;
    int erased = 0;

    if (!gedp || !dp || !gedp->i || !gedp->i->ged_gdp ||
	!gedp->i->ged_gdp->gd_headDisplay)
	return 0;

    _ged_dl_path_sync(gedp);

    hdlp = gedp->i->ged_gdp->gd_headDisplay;
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	struct display_list *next_gdlp = BU_LIST_PNEXT(display_list, gdlp);
	struct bv_scene_obj *sp;
	int gdlp_erased = 0;

	if (gdlp->dl_dp == (const void *)dp) {
	    _dl_freeDisplayListItem(gedp, gdlp);
	    erased = 1;
	    gdlp = next_gdlp;
	    continue;
	}

	sp = BU_LIST_NEXT(bv_scene_obj, &gdlp->dl_head_scene_obj);
	while (BU_LIST_NOT_HEAD(sp, &gdlp->dl_head_scene_obj)) {
	    struct bv_scene_obj *nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
	    const struct ged_bv_data *bdata =
		(const struct ged_bv_data *)sp->s_u_data;

	    if (bdata && bdata->s_fullpath.fp_len > 0 &&
		db_full_path_search(&bdata->s_fullpath, dp)) {
		if (!gdlp_erased)
		    _ged_dl_scene_path_invalidate(gedp, gdlp);
		erase_scene_obj(gedp, gdlp, sp);
		gdlp_erased = 1;
		erased = 1;
	    }

	    sp = nsp;
	}

	if (gdlp_erased && BU_LIST_IS_EMPTY(&gdlp->dl_head_scene_obj))
	    _dl_freeDisplayListItem(gedp, gdlp);

	gdlp = next_gdlp;
    }

    return erased;
}


static int
scene_obj_is_annotation(const struct bv_scene_obj *sp)
{
    const struct ged_bv_data *bdata;
    const struct directory *dp;

    if (!sp || !sp->s_u_data)
	return 0;
    bdata = (const struct ged_bv_data *)sp->s_u_data;
    if (!bdata->s_fullpath.fp_len)
	return 0;
    dp = DB_FULL_PATH_CUR_DIR(&bdata->s_fullpath);
    return dp && dp->d_minor_type == ID_ANNOT;
}


void
color_soltab(struct db_i *dbip, struct bv_scene_obj *sp)
{
    static const unsigned char default_annotation_color[3] = {255, 255, 255};
    const struct mater *mp;
    const int is_annotation = scene_obj_is_annotation(sp);

    sp->s_old.s_cflag = 0;

    /* the user specified the color, so use it */
    if (sp->s_old.s_uflag) {
	sp->s_color[0] = sp->s_old.s_basecolor[0];
	sp->s_color[1] = sp->s_old.s_basecolor[1];
	sp->s_color[2] = sp->s_old.s_basecolor[2];

	return;
    }

    /* Region-ID colors describe regions, not annotation leaves.  An
     * annotation without a supplied or inherited color has its own white
     * default instead of the legacy red placeholder in s_basecolor. */
    if (is_annotation && sp->s_old.s_dflag) {
	memcpy(sp->s_color, default_annotation_color,
	    sizeof(default_annotation_color));
	return;
    }

    if (dbip && !is_annotation) {
	for (mp = db_mater_head(dbip); mp != MATER_NULL; mp = mp->mt_forw) {
	    if (sp->s_old.s_regionid <= mp->mt_high &&
		sp->s_old.s_regionid >= mp->mt_low) {
		sp->s_color[0] = mp->mt_r;
		sp->s_color[1] = mp->mt_g;
		sp->s_color[2] = mp->mt_b;

		return;
	    }
	}
    }

    /*
     * There is no region-id-based coloring entry in the
     * table, so use the combination-record ("mater"
     * command) based color if one was provided. Otherwise,
     * use the default wireframe color.
     * This is the "new way" of coloring things.
     */

    /* use wireframe_default_color */
    if (sp->s_old.s_dflag)
	sp->s_old.s_cflag = 1;

    /* Be conservative and copy color anyway, to avoid black */
    sp->s_color[0] = sp->s_old.s_basecolor[0];
    sp->s_color[1] = sp->s_old.s_basecolor[1];
    sp->s_color[2] = sp->s_old.s_basecolor[2];
}


/*
 * Pass through the solid table and set pointer to appropriate
 * mater structure.
 */
void
dl_color_soltab(struct bu_list *hdlp, struct db_i *dbip)
{
    if (!hdlp)
	return;

    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct bv_scene_obj *sp;

    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	for (BU_LIST_FOR(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    color_soltab(dbip, sp);
	}

	gdlp = next_gdlp;
    }
}

static void
solid_append_vlist(struct bv_scene_obj *sp, struct bv_vlist *vlist)
{
    if (BU_LIST_IS_EMPTY(&(sp->s_vlist))) {
	sp->s_vlen = 0;
    }

    sp->s_vlen += bv_vlist_cmd_cnt(vlist);
    BU_LIST_APPEND_LIST(&(sp->s_vlist), &(vlist->l));
}

static void
solid_copy_vlist(struct db_i *UNUSED(dbip), struct bv_scene_obj *sp, struct bv_vlist *vlist, struct bu_list *vlfree)
{
    BU_LIST_INIT(&(sp->s_vlist));
    bv_vlist_copy(vlfree, &(sp->s_vlist), (struct bu_list *)vlist);
    sp->s_vlen = bv_vlist_cmd_cnt((struct bv_vlist *)(&(sp->s_vlist)));
}


int invent_solid(struct ged *gedp, char *name, struct bu_list *vhead, long int rgb, int copy,
		 fastf_t transparency, int dmode, int csoltab)
{
    if (!gedp || !gedp->ged_gvp)
	return 0;

    struct db_i *dbip = gedp->dbip;
    struct directory *dp;
    struct bv_scene_obj *sp;
    struct display_list *gdlp;
    unsigned char type='0';
    struct bu_list *vlfree = &rt_vlfree;

    if (dbip == DBI_NULL)
	return 0;

    if ((dp = db_lookup(dbip, name, LOOKUP_QUIET)) != RT_DIR_NULL) {
	if (dp->d_addr != RT_DIR_PHONY_ADDR) {
	    bu_log("invent_solid(%s) would clobber existing database entry, ignored\n", name);
	    return -1;
	}

	/*
	 * Name exists from some other overlay,
	 * zap any associated solids
	 */
	dl_erasePathFromDisplay(gedp, name, 0);
    }

    /* Obtain a fresh solid structure, and fill it in */
    sp = _ged_dl_get_scene_obj(gedp->ged_gvp);
    if (!sp)
	return -1;
    struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;

    /* Need to enter phony name in directory structure */
    dp = db_diradd(dbip, name, RT_DIR_PHONY_ADDR, 0, RT_DIR_SOLID, (void *)&type);

    if (copy) {
	solid_copy_vlist(dbip, sp, (struct bv_vlist *)vhead, vlfree);
    } else {
	solid_append_vlist(sp, (struct bv_vlist *)vhead);
	BU_LIST_INIT(vhead);
    }
    bv_scene_obj_bound(sp, gedp->ged_gvp);

    /* set path information -- this is a top level node */
    db_add_node_to_full_path(&bdata->s_fullpath, dp);

    gdlp = _ged_dl_addToDisplay(gedp, name);

    sp->s_iflag = DOWN;
    sp->s_soldash = 0;
    sp->s_old.s_Eflag = 1;            /* Can't be solid edited! */
    sp->s_color[0] = sp->s_old.s_basecolor[0] = (rgb>>16) & 0xFF;
    sp->s_color[1] = sp->s_old.s_basecolor[1] = (rgb>> 8) & 0xFF;
    sp->s_color[2] = sp->s_old.s_basecolor[2] = (rgb) & 0xFF;
    sp->s_old.s_regionid = 0;
    sp->s_dlist = 0;

    sp->s_old.s_uflag = 0;
    sp->s_old.s_dflag = 0;
    sp->s_old.s_cflag = 0;
    sp->s_old.s_wflag = 0;

    sp->s_os->transparency = transparency;
    sp->s_os->s_dmode = dmode;

    /* Solid successfully drawn, add to linked list of solid structs */
    BU_LIST_APPEND(gdlp->dl_head_scene_obj.back, &sp->l);
    _ged_dl_scene_path_insert(gedp, gdlp, sp);

    if (csoltab)
	color_soltab(gedp->dbip, sp);

    ged_create_vlist_solid_cb(gedp, sp);

    return 0;           /* OK */

}

void
dl_set_iflag(struct bu_list *hdlp, int iflag)
{
    struct display_list *gdlp;
    struct display_list *next_gdlp;
    struct bv_scene_obj *sp;
    /* calculate the bounding for of all solids being displayed */
    gdlp = BU_LIST_NEXT(display_list, hdlp);
    while (BU_LIST_NOT_HEAD(gdlp, hdlp)) {
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);

	for (BU_LIST_FOR(sp, bv_scene_obj, &gdlp->dl_head_scene_obj)) {
	    sp->s_iflag = iflag;
	}

	gdlp = next_gdlp;
    }
}



unsigned long long
dl_name_hash(struct ged *gedp)
{
    if (!BU_LIST_NON_EMPTY(gedp->i->ged_gdp->gd_headDisplay))
	return 0;

    struct bu_data_hash_state *state = bu_data_hash_create();
    if (!state)
	return 0;

    struct display_list *gdlp;
    struct display_list *next_gdlp;
    gdlp = BU_LIST_NEXT(display_list, gedp->i->ged_gdp->gd_headDisplay);
    while (BU_LIST_NOT_HEAD(gdlp, gedp->i->ged_gdp->gd_headDisplay)) {
	struct bv_scene_obj *sp;
	struct bv_scene_obj *nsp;
	next_gdlp = BU_LIST_PNEXT(display_list, gdlp);
	sp = BU_LIST_NEXT(bv_scene_obj, &gdlp->dl_head_scene_obj);
	while (BU_LIST_NOT_HEAD(sp, &gdlp->dl_head_scene_obj)) {
	    nsp = BU_LIST_PNEXT(bv_scene_obj, sp);
	    if (sp->s_u_data) {
		struct ged_bv_data *bdata = (struct ged_bv_data *)sp->s_u_data;
		for (size_t i = 0; i < bdata->s_fullpath.fp_len; i++) {
		    struct directory *dp = bdata->s_fullpath.fp_names[i];
		    bu_data_hash_update(state, dp->d_namep, strlen(dp->d_namep));
		}
	    }
	    sp = nsp;
	}
	gdlp = next_gdlp;
    }

    unsigned long long hash_val = bu_data_hash_val(state);
    bu_data_hash_destroy(state);

    return hash_val;
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
