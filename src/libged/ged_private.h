/*                   G E D _ P R I V A T E . H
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
/** @file ged_private.h
 *
 * Private header for libged.
 *
 */

#ifndef LIBGED_GED_PRIVATE_H
#define LIBGED_GED_PRIVATE_H

#include "common.h"

#include <time.h>

#include "bu/avs.h"
#include "bu/cmd.h"
#include "bg/spsr.h"
#include "bg/trimesh.h"
#include "rt/db4.h"
#include "raytrace.h"
#include "rt/geom.h"
#include "bv/defines.h"
#include "bv/util.h"
#include "ged.h"
#include "ged/edit.h"
#include "ged/scene.h"
#include "include/plugin.h"

#ifdef __cplusplus

#include <atomic>
#include <map>
#include <set>
#include <stack>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "rt/edit.h"
#include "rt/db_fullpath.h"

#endif

struct ged_qray_color {
    unsigned char r;
    unsigned char g;
    unsigned char b;
};

struct ged_qray_fmt {
    char type;
    struct bu_vls fmt;
};

struct vd_curve {
    struct bu_list      l;
    char                vdc_name[RT_VDRW_MAXNAME+1];    /**< @brief name array */
    long                vdc_rgb;        /**< @brief color */
    struct bu_list      vdc_vhd;        /**< @brief head of list of vertices */
};
#define VD_CURVE_NULL   ((struct vd_curve *)NULL)

struct ged_drawable {
    struct bu_list              *gd_headDisplay;        /**< @brief  head of display list */
    struct bu_list              *gd_headVDraw;          /**< @brief  head of vdraw list */
    struct vd_curve             *gd_currVHead;          /**< @brief  current vdraw head */

    ged_drawable_notify_func_t  gd_rtCmdNotify; /**< @brief  function called when rt command completes */

    int                         gd_uplotOutputMode;     /**< @brief  output mode for unix plots */

    /* qray state */
    struct bu_vls               gd_qray_basename;       /**< @brief  basename of query ray vlist */
    struct bu_vls               gd_qray_script;         /**< @brief  query ray script */
    char                        gd_qray_effects;        /**< @brief  t for text, g for graphics or b for both */
    int                         gd_qray_cmd_echo;       /**< @brief  0 - don't echo command, 1 - echo command */
    struct ged_qray_fmt         *gd_qray_fmts;
    struct ged_qray_color       gd_qray_odd_color;
    struct ged_qray_color       gd_qray_even_color;
    struct ged_qray_color       gd_qray_void_color;
    struct ged_qray_color       gd_qray_overlap_color;
    int                         gd_shaded_mode;         /**< @brief  1 - draw bots shaded by default */
};


/* Native erase option storage shared by its schemas and executors. */
struct ged_erase_legacy_args {
    int recursive;
    int attributes;
    int match_any;
};

struct ged_erase_new_args {
    const char *view;
    int mode;
};


#ifdef __cplusplus

struct ged_db_change_service;
class DbiState;

struct ged_db_change_batch {
    uint64_t revision = 0;
    std::set<std::string> added;
    std::set<std::string> modified;
    std::set<std::string> removed;
    std::map<std::string, std::string> renamed;
    std::set<std::string> paths;
    bool structural = false;
    bool nref_dirty = false;
    bool rebuild = false;
};

typedef unsigned int (*ged_db_change_reconcile_func_t)(struct ged *,
	const ged_db_change_batch &, void *);
ged_db_change_service *ged_db_change_service_create();
void ged_db_change_service_destroy(ged_db_change_service *);
void ged_db_change_reconciler_set_private(struct ged *,
	ged_db_change_reconcile_func_t, void *);
void ged_db_change_reconciler_clear_private(struct ged *, void *);
void ged_db_change_database_reset_private(struct ged *);
void ged_db_change_record_private(struct ged *, const struct ged_event *, size_t);
bool ged_db_index_prepare_private(struct ged *);
struct ged_db_index_child;
bool ged_db_index_edge_private(struct ged *, unsigned long long,
	unsigned long long, struct ged_db_index_child *);
using ged_db_index_change_func_t = void (*)(const char *, int,
	const std::unordered_set<unsigned long long> &, void *);
void ged_db_index_change_callback_private(struct ged *, ged_db_index_change_func_t, void *);
void ged_db_index_dependencies_private(struct ged *,
	const std::unordered_set<unsigned long long> &,
	std::unordered_set<unsigned long long> &);

class Ged_Internal {
    public:
	~Ged_Internal();

	struct ged *gedp = nullptr;
	ged_db_change_service *db_changes = nullptr;
	std::map<ged_func_ptr, std::pair<bu_clbk_t, void *>> cmd_prerun_clbk;
	std::map<ged_func_ptr, std::pair<bu_clbk_t, void *>> cmd_during_clbk;
	std::map<ged_func_ptr, std::pair<bu_clbk_t, void *>> cmd_postrun_clbk;
	std::map<ged_func_ptr, std::pair<bu_clbk_t, void *>> cmd_linger_clbk;

	std::map<bu_clbk_t, int> clbk_recursion_depth_cnt;
	std::map<std::string, int> cmd_recursion_depth_cnt;

	std::stack<std::string> exec_stack;
	ged_exec_owner_dispatch_t owner_dispatch = nullptr;
	void *owner_dispatch_data = nullptr;
	enum class command_state { idle, running, cancelled };
	std::atomic<command_state> exec_state{command_state::idle};
	size_t terminal_columns = 0;

	void *nirt_process = nullptr;
	void (*nirt_process_destroy)(void *) = nullptr;

	std::map<std::string, void *> dm_map;

	/* Normalized paths represented by the legacy display-list chain.  The
	 * index handles ordinary hierarchy queries; instance-qualified or malformed
	 * paths retain the established database-parser and linked-list behavior.
	 * The endpoint sentinels detect additions made through the legacy API. */
	std::map<std::string, struct display_list *> display_paths;
	const void *display_paths_first = nullptr;
	const void *display_paths_last = nullptr;
	size_t display_paths_complex = 0;

	/* Canonical scene paths within each display root.  List endpoints
	 * detect append-only legacy users that bypass the indexed API. */
	struct scene_path_index {
	    std::multimap<std::string, struct bv_scene_obj *> paths;
	    const void *first = nullptr;
	    const void *last = nullptr;
	};
	std::map<struct display_list *, scene_path_index> display_scene_paths;

	// Persisting state between loadview and preview
	// commands and subcommands.
	vect_t ged_eye_model = VINIT_ZERO;
	mat_t ged_viewrot = MAT_INIT_ZERO;

	// Independently identified edit sessions.  edit_defaults records the
	// command layer's selected session without making path uniqueness a
	// transaction-layer policy.
	struct ged_edit_buf_entry {
	    std::string path;
	    struct db_full_path dfp;
	    struct rt_edit *s;
	    struct directory *write_dp = RT_DIR_NULL;
	    enum ged_edit_session_target target = GED_EDIT_TARGET_OBJECT;
	    std::string occurrence_name;
	    int occurrence_index = 0;
	    std::vector<std::string> path_names;
	    std::vector<int> path_instances;
	    uint64_t id = 0;
	    uint64_t generation = 1;
	    uint64_t revision = 0;
	    int last_cmd = 0;
	    bool dirty = false;
	    bool checkpoint_dirty = false;
	    bool committing = false;
	};
	std::unordered_map<std::string, ged_edit_buf_entry> edit_buf;
	std::unordered_map<std::string, std::string> edit_defaults;
	struct ged_edit_pending_event {
	    enum ged_edit_session_event_kind kind;
	    ged_edit_session_ref session;
	    std::string path;
	    std::string replacement_path;
	    enum ged_edit_session_invalidation_reason invalidation_reason =
		GED_EDIT_INVALIDATION_NONE;
	    uint64_t revision = 0;
	    int command_id = 0;
	};
	uint64_t edit_owner = 0;
	uint64_t edit_next_id = 1;
	uint64_t edit_next_observer = 1;
	int edit_dispatch_depth = 0;
	std::map<ged_edit_observer_token,
	    std::pair<ged_edit_observer_func_t, void *> > edit_observers;
	std::vector<ged_edit_pending_event> edit_pending_events;
	struct db_i *edit_dbip = nullptr;
	bool edit_closing = false;

	uint64_t scene_revision = 0;
	DbiState *scene_renderer = nullptr;
	ged_scene_observer_token scene_next_observer = 1;
	std::map<ged_scene_observer_token,
	    std::pair<ged_scene_observer_func_t, void *> > scene_observers;
	/* Lazily built, database-change-aware object-name completion index. */
	void *cmd_completion_cache = nullptr;
};

#else

#define Ged_Internal void

#endif

struct ged_impl {
    uint32_t magic;
    Ged_Internal *i;

    struct ged_drawable *ged_gdp;
    struct ged_db_index *ged_db_indexp;
    struct ged_event_service *ged_event_servicep;
    struct ged_selection_state *ged_selection_statep;
};

__BEGIN_DECLS

struct ged_db_index *ged_db_index_create(struct ged *gedp);
void ged_db_index_destroy(struct ged_db_index *index);
void ged_db_index_database_set_private(struct ged *gedp, struct db_i *dbip);
struct ged_event_service *ged_event_service_create(struct ged *gedp);
void ged_event_service_destroy(struct ged_event_service *service);
struct ged_selection_state *ged_selection_state_create(struct ged *gedp);
void ged_selection_state_destroy(struct ged_selection_state *state);
void ged_selection_database_reset_private(struct ged *gedp);
void ged_dbi_state_create_private(struct ged *gedp);
void ged_dbi_state_destroy_private(struct ged *gedp);
GED_EXPORT int ged_scene_path_color_private(struct ged *gedp, const char *path,
	struct bu_color *color);
typedef int (*ged_selection_present_func_t)(struct ged *, void *);
void ged_selection_presenter_set_private(struct ged *gedp,
	ged_selection_present_func_t present, void *client_data);
void ged_selection_presenter_clear_private(struct ged *gedp,
	ged_selection_present_func_t present, void *client_data);
void ged_event_database_set_private(struct ged *gedp, struct db_i *dbip);
/* Release the private completion cache while its database callback table is
 * still alive. */
void _ged_cmd_completion_cache_clear(struct ged *gedp);
GED_EXPORT size_t _ged_cmd_completion_cache_policy_count(struct ged *gedp);
void _ged_cmd_semantic_provider_registry_reset(void);
ged_func_ptr _ged_cmd_func(const char *name);
ged_func_ptr _ged_cmd_acquire(const char *name);
void _ged_cmd_release(void);
/* Pin registry-owned callbacks and metadata across one non-command operation.
 * An active operation may nest while shutdown is waiting; new external access
 * and every mutation are rejected once teardown begins. */
int _ged_registry_access_acquire(void);
int _ged_registry_mutation_acquire(void);
void _ged_registry_access_release(void);
size_t _ged_registry_access_depth(void);

#ifndef FALSE
#  define FALSE 0
#endif

#ifndef TRUE
#  define TRUE 1
#endif

#define _GED_V4_MAXNAME NAMESIZE
/* Default libged column width assumption */
#define _GED_TERMINAL_WIDTH 80
#define _GED_COLUMNS ((_GED_TERMINAL_WIDTH + _GED_V4_MAXNAME - 1) / _GED_V4_MAXNAME)

#define _GED_CPEVAL      0
#define _GED_LISTPATH    1
#define _GED_LISTEVAL    2
#define _GED_EVAL_ONLY   3

#define _GED_SHADED_MODE_UNSET -1
#define _GED_WIREFRAME          0
#define _GED_SHADED_MODE_BOTS   1
#define _GED_SHADED_MODE_ALL    2
#define _GED_BOOL_EVAL          3
#define _GED_HIDDEN_LINE        4
#define _GED_SHADED_MODE_EVAL   5
#define _GED_WIREFRAME_EVAL     6

#define _GED_DRAW_WIREFRAME 1
#define _GED_DRAW_NMG_POLY  3

#define _GED_TREE_AFLAG 0x01
#define _GED_TREE_CFLAG 0x02

/* Container for defining sub-command structures */
#define _GED_FUNTAB_UNLIMITED -1

#define GED_CMD_RECURSION_LIMIT 100

/* Callback management related structures */
#define GED_REFRESH_FUNC_NULL ((ged_refresh_func_t)0)
#define GED_CREATE_VLIST_SOLID_FUNC_NULL ((ged_create_vlist_solid_func_t)0)
#define GED_CREATE_VLIST_DISPLAY_LIST_FUNC_NULL ((ged_create_vlist_display_list_func_t)0)
#define GED_DESTROY_VLIST_FUNC_NULL ((ged_destroy_vlist_func_t)0)

/* Common flags used by multiple GED commands for help printing */
#define HELPFLAG "--print-help"
#define PURPOSEFLAG "--print-purpose"

// Private bookkeeping structure used by callback handlers
struct ged_callback_state {
    int ged_refresh_handler_cnt;
    int ged_output_handler_cnt;
    int ged_create_vlist_scene_obj_callback_cnt;
    int ged_create_vlist_display_list_callback_cnt;
    int ged_destroy_vlist_callback_cnt;
    int ged_io_handler_callback_cnt;
};

/* These are wrapper functions, that should be called by libged code instead of
 * the callback pointers supplied by the client (if any).  They will do the boilerplate
 * bookkeeping and validation required by callbacks.
 */
GED_EXPORT extern void ged_refresh_cb(struct ged *);
GED_EXPORT extern void ged_output_handler_cb(struct ged *, char *);
GED_EXPORT extern void ged_create_vlist_solid_cb(struct ged *, struct bv_scene_obj *);
GED_EXPORT extern void ged_create_vlist_display_list_cb(struct ged *, struct display_list *);
GED_EXPORT extern void ged_destroy_vlist_cb(struct ged *, unsigned int, int);
GED_EXPORT extern void ged_io_handler_cb(struct ged *, void *, int);

/* Data for tree walk */
struct draw_data_t {
    struct db_i *dbip;
    struct bv_scene_group *g;
    struct bview *v;
    struct bv_obj_settings *vs;
    const struct bn_tol *tol;
    const struct bg_tess_tol *ttol;
    struct bu_color c;
    int color_inherit;
    int bool_op;
    struct bv_mesh_lod_context *mesh_c;

    /* To avoid the need for multiple subtree walking
     * functions, we also set up to support a bounding
     * only walk. */
    int bound_only;
    int skip_subtractions;
    int have_bbox;
    point_t min;
    point_t max;
#ifdef __cplusplus
    std::map<struct directory *, fastf_t> *s_size;
#endif
};

GED_EXPORT void draw_gather_paths(struct db_full_path *path, mat_t *curr_mat, void *client_data);

GED_EXPORT void vls_col_item(struct bu_vls *str, const char *cp);
GED_EXPORT void vls_col_eol(struct bu_vls *str);

/* defined in ged.c */
GED_EXPORT extern struct db_i *_ged_open_dbip(const char *filename,
				   int existing_only);

/* defined in comb.c */
GED_EXPORT extern struct directory *_ged_combadd(struct ged *gedp,
				      struct directory *objp,
				      char *combname,
				      int region_flag,
				      db_op_t relation,
				      int ident,
				      int air);
GED_EXPORT extern int _ged_combadd2(struct ged *gedp,
			 char *combname,
			 int argc,
			 const char *argv[],
			 int region_flag,
			 db_op_t relation,
			 int ident,
			 int air,
			 matp_t m,
			 int validate);

/* defined in display_list.c */
GED_EXPORT extern struct bv_scene_obj *_ged_dl_get_scene_obj(struct bview *v);
extern struct display_list *_ged_dl_addToDisplay(struct ged *gedp, const char *name);
GED_EXPORT extern void _dl_eraseAllNamesFromDisplay(struct ged *gedp, const char *name, const int skip_first);
GED_EXPORT extern void _dl_eraseAllPathsFromDisplay(struct ged *gedp, const char *path, const int skip_first);
GED_EXPORT extern void _ged_erase_legacy_overlap_plot(struct ged *gedp);
extern void _dl_freeDisplayListItem(struct ged *gedp, struct display_list *gdlp);
GED_EXPORT extern int dl_bounding_sph(struct bu_list *hdlp, vect_t *min, vect_t *max, int pflag);

/* defined in ged.cpp */
extern void _ged_dl_path_sync(struct ged *gedp);
extern int _ged_dl_path_lookup(struct ged *gedp, const char *path,
                               struct display_list **ancestor, int *exact);
extern int _ged_dl_path_has_related(struct ged *gedp, const char *path);
extern void _ged_dl_path_insert(struct ged *gedp, const char *path, struct display_list *entry);
extern void _ged_dl_path_remove(struct ged *gedp, const char *path);
extern void _ged_dl_path_invalidate(struct ged *gedp);
extern void _ged_dl_path_clear(struct ged *gedp);
extern int _ged_dl_scene_path_matches(struct ged *gedp,
	struct display_list *entry, const struct db_full_path *path,
	struct bu_ptbl *matches);
extern void _ged_dl_scene_path_insert(struct ged *gedp,
	struct display_list *entry, struct bv_scene_obj *sp);
extern void _ged_dl_scene_path_remove(struct ged *gedp,
	struct display_list *entry, struct bv_scene_obj *sp);
extern void _ged_dl_scene_path_invalidate(struct ged *gedp,
	struct display_list *entry);

GED_EXPORT extern void color_soltab(struct db_i *dbip, struct bv_scene_obj *sp);

/* defined in ged_util.cpp */
GED_EXPORT extern int _ged_parse_finite_fastf(struct bu_vls *msg,
				       const char *label,
				       const char *value,
				       fastf_t *result);
GED_EXPORT extern int _ged_validate_arb(struct ged *gedp,
				const struct rt_db_internal *intern,
				const char *failure_action,
				int expected_type,
				struct rt_arb_internal *suggested,
				int *suggested_type);
GED_EXPORT extern void _ged_append_arb_in_suggestion(struct ged *gedp,
					      const char *name,
					      int arb_type,
					      const struct rt_arb_internal *arb);
GED_EXPORT extern void _ged_append_arb_put_suggestion(struct ged *gedp,
					       const char *command,
					       const char *name,
					       const struct rt_arb_internal *arb);

/* defined in draw.c */
GED_EXPORT extern void _ged_cvt_vlblock_to_solids(struct ged *gedp,
				       struct bv_vlblock *vbp,
				       const char *name,
				       int copy);

/* defined in editit.c */
GED_EXPORT extern int _ged_editit(struct ged *gedp,
	               const char *editstring,
		       const char *file);

GED_EXPORT extern int _ged_get_obj_bounds2(struct ged *gedp,
				int argc,
				const char *argv[],
				struct _ged_trace_data *gtdp,
				point_t rpp_min,
				point_t rpp_max);

/* defined in get_obj_bounds.c: "tight" AABB that accounts for subtracted
 * (OP_SUBTRACT) material by bounding a Cauchy-Crofton-converged point set from
 * the ray-traced, boolean-evaluated geometry.  Unlike
 * rt_obj_bounds()/rt_bound_tree(), which discard the RPP of
 * negative members and therefore never shrink to reflect carved-away material,
 * this contracts the box to the evaluated geometry (approximate, to the ray
 * sampling resolution).  Falls back to the loose bound on any failure. */
GED_EXPORT extern int _ged_obj_tight_bounds(struct ged *gedp,
				int argc,
				const char *argv[],
				int use_air,
				point_t rpp_min,
				point_t rpp_max);

/* Boolean-evaluated oriented bounding box.  Corners use ARB8 ordering. */
GED_EXPORT extern int _ged_obj_oriented_bounds(struct ged *gedp,
				int argc,
				const char *argv[],
				int use_air,
				int evaluated,
				point_t corners[8]);

/*  defined in get_solid_kp.c */
GED_EXPORT extern int _ged_get_solid_keypoint(struct ged *const gedp,
				   fastf_t *const pt,
				   const struct rt_db_internal *const ip,
				   const fastf_t *const mat);

/* defined in how.c */
GED_EXPORT extern struct directory **_ged_build_dpp(struct ged *gedp,
					 const char *path);

/* defined in list.c */
GED_EXPORT extern void _ged_do_list(struct ged *gedp,
			 struct directory *dp,
			 int verbose);

/* defined in rt.c */
GED_EXPORT extern void
_ged_rt_output_handler(void *clientData, int mask);

GED_EXPORT extern void _ged_rt_set_eye_model(struct ged *gedp,
				  vect_t eye_model);
GED_EXPORT extern int _ged_run_rt(
	struct ged *gdp,
       	int cmd_len,
       	const char **gd_rt_cmd,
       	int argc,
       	const char **argv,
       	int stdout_is_txt,
       	int *pid,
	bu_clbk_t end_clbk,
	void *end_clbk_data,
	const struct bu_process_create_info *create_info);

GED_EXPORT extern void _ged_rt_write(struct ged *gedp,
			  FILE *fp,
			  vect_t eye_model,
			  int argc,
			  const char **argv);

/* defined in rtcheck.c */
GED_EXPORT extern void _ged_wait_status(struct bu_vls *logstr,
			     int status);

/* defined in ged_util.cpp */
GED_EXPORT struct directory **
_ged_dir_getspace(struct db_i *dbip,
		  size_t num_entries);

/* defined in vutil.c */
GED_EXPORT extern int _ged_do_rot(struct ged *gedp,
		       char coord,
		       mat_t rmat,
		       int (*func)(struct ged *, char, char, mat_t));
GED_EXPORT extern int _ged_do_slew(struct ged *gedp,
			vect_t svec);
GED_EXPORT extern int _ged_do_tra(struct ged *gedp,
		       char coord,
		       vect_t tvec,
		       int (*func)(struct ged *, char, vect_t));

/* Internal implementation of ged_results - since the
 * details of the struct are not for public access,
 * the real definition of the struct goes here.  The public
 * header has only the notion of a ged_results structure.*/
struct ged_results {
    int ret;
    struct bu_ptbl *results_tbl;
};

/* defined in ged_util.c */

/* Called by ged_init */
extern int _ged_results_init(struct ged_results *results);

/* This function adds a copy of result_string into the results container.
 * To duplicate a VLS string, use bu_vls_addr to wrap the vls before
 * passing it to _ged_results_add, e.g.:
 *
 * _ged_results_add(gedp->ged_results, bu_vls_addr(my_vls_ptr));
 *
 */
GED_EXPORT extern int _ged_results_add(struct ged_results *results, const char *result_string);

/* defined in ged_util.c */

/**
 * Given two pointers to pointers to directory entries, do a string
 * compare on the respective names and return that value.
 */
GED_EXPORT extern int cmpdirname(const void *a, const void *b, void *arg);

/**
 * Given two pointers to pointers to directory entries, compare
 * the dp->d_len sizes.
 */
GED_EXPORT extern int cmpdlen(const void *a, const void *b, void *arg);


/**
 * Given a pointer to a list of pointers to names and the number of
 * names in that list, sort and print that list in column order over
 * the supplied terminal width.
 */
GED_EXPORT extern void _ged_vls_col_pr4v(struct bu_vls *vls,
			      struct directory **list_of_names,
			      size_t num_in_list,
			      int no_decorate,
			      int ssflag, size_t terminal_columns);


GED_EXPORT extern int invent_solid(struct ged *gedp, char *name, struct bu_list *vhead, long int rgb, int copy, fastf_t transparency, int dmode, int csoltab);

#if 0
/**
 * Characterize a path specification (search command style).
 *
 * Return flags characterizing the path specifier, as defined below:
 */
#define GED_PATHSPEC_INVALID   1ULL << 1
#define GED_PATHSPEC_SPECIFIC  1ULL << 2
#define GED_PATHSPEC_LOCAL     1ULL << 3
#define GED_PATHSPEC_FLAT      1ULL << 4

GED_EXPORT extern unsigned long long
_ged_characterize_path_spec(struct bu_vls *normalized,
	struct ged *gedp, const char *pathspec
	);
#endif

/* Function to read in density information, either from a file or from the
 * database itself. Implements the following priority order:
 *
 * 1. filename explicitly supplied to function.
 * 2. Density information stored in the .g database.
 * 3. A .density file in the same directory as the .g file
 * 4. A .density file in the user's HOME directory
 *
 * Note that this function does *not* store the density information in the
 * current .g once read.  To store density information in a .g file, use
 * the "mater -d load" command.
 *
 */
GED_EXPORT extern int _ged_read_densities(struct analyze_densities **dens, char **den_src, struct ged *gedp, const char *filename, int fault_tolerant);

#define GED_DB_DENSITY_OBJECT "_DENSITIES" 

/**
 * Routine for checking argc/argv list for existing objects and sorting anything
 * that isn't a valid object to the end of the list.  Returns the number of
 * argv entries where db_lookup failed.  Optionally takes a pointer to a directory
 * pointer array and will stash found directory pointers there - caller must make
 * sure the allocated array is large enough to hold up to argc pointers.
 */
GED_EXPORT extern int
_ged_sort_existing_objs(struct db_i *dbip, int argc, const char *argv[], struct directory **dpa);


GED_EXPORT extern int ged_view_data_lines(struct ged *gedp, int argc, const char *argv[]);

GED_EXPORT extern int ged_repair(struct ged *gedp, int argc, const char **argv);


GED_EXPORT extern void ged_push_scene_obj(struct ged *gedp, struct bv_scene_obj *sp);
GED_EXPORT extern struct bv_scene_obj *ged_pop_scene_obj(struct ged *gedp);
GED_EXPORT extern const struct bu_arg_schema *_ged_cmd_native_schema(const char *cmd);
GED_EXPORT extern const struct ged_cmd_grammar *_ged_cmd_grammar(const char *cmd);
GED_EXPORT extern const struct ged_cmd_grammar ged_search_grammar;
GED_EXPORT extern const struct ged_cmd_grammar ged_erase_grammar;
GED_EXPORT extern const struct ged_cmd_grammar ged_select_grammar;
GED_EXPORT extern const struct ged_cmd_grammar ged_rselect_grammar;
GED_EXPORT extern const struct ged_cmd_grammar ged_view_grammar;
GED_EXPORT extern const struct ged_cmd_grammar ged_view2_grammar;
GED_EXPORT extern const struct bu_arg_schema ged_select_legacy_schema;
GED_EXPORT extern const struct bu_arg_schema ged_rselect_legacy_schema;
GED_EXPORT extern const struct bu_arg_schema ged_select_new_schema;
GED_EXPORT extern const struct bu_arg_tree ged_select_new_tree;
GED_EXPORT extern const struct bu_arg_schema ged_view_native_schema;
GED_EXPORT extern const struct bu_arg_schema ged_view2_native_schema;
GED_EXPORT extern const struct bu_arg_schema ged_view_knob_schema;
GED_EXPORT extern const struct bu_arg_schema ged_view_lod_schema;
GED_EXPORT extern const struct bu_arg_forms ged_view_lod_forms;
GED_EXPORT extern char *ged_view_lod_grammar_json(void);
GED_EXPORT extern char *ged_view_lod_help(const char *invocation);
GED_EXPORT extern int ged_view_lod_core(struct ged *gedp, struct bview *view,
	int argc, const char **argv);
GED_EXPORT extern const struct bu_arg_tree ged_view_tree;
GED_EXPORT extern const struct bu_arg_tree ged_view2_tree;
GED_EXPORT extern const struct bu_arg_schema ged_erase_legacy_schema;
GED_EXPORT extern const struct bu_arg_schema ged_erase_new_schema;

/* GED adapters materialize database-aware completion candidates after libbu's
 * first-class command form set has selected a schema or tree. */
GED_EXPORT extern int ged_cmd_native_forms_validate(struct ged *gedp,
	const struct bu_arg_forms *forms,
	const char *input, size_t cursor_pos, struct ged_cmd_validate_result *result);
GED_EXPORT extern int ged_cmd_native_forms_analyze(struct ged *gedp,
	const struct bu_arg_forms *forms,
	const char *input, struct ged_cmd_analysis *analysis);
GED_EXPORT extern char *ged_cmd_native_forms_describe_json(
	const struct bu_arg_forms *forms);
GED_EXPORT extern char *ged_cmd_native_forms_help(
	const struct bu_arg_forms *forms, const char *invocation);
GED_EXPORT extern int ged_cmd_native_forms_lint(
	const struct bu_arg_forms *forms, struct bu_vls *msgs);

/* The GED search command owns these leading options.  The expression grammar
 * itself is published by librt/search.h; keeping this small command prefix in
 * one shared vocabulary prevents the executor and grammar adapter from
 * maintaining divergent spellings. */
struct ged_search_top_args {
    int hidden;
    int quiet;
    int help;
    long verbosity;
};

GED_EXPORT extern const struct bu_arg_schema ged_search_top_schema;
GED_EXPORT extern int ged_search_top_option_parse(const char *word,
	struct ged_search_top_args *args);

#ifdef __cplusplus
/* Parser-owned edit subcommands use this small execution/help interface.
 * It is deliberately independent of command-schema representation. */
class ged_subcmd {
    public:
	virtual std::string usage()   { return std::string(""); }
	virtual std::string purpose() { return std::string(""); }
	virtual int exec(struct ged *, void *, int, const char **) { return BRLCAD_ERROR; }
};
#endif

/* Temporary edit buffer API (defined in edit_buf.cpp).
 *
 * Maintains command-selected edit sessions that survive across invocations.
 * Public clients use opaque session references and may create parallel
 * variants for the same path.
 *
 * All functions are no-ops when gedp, dfp, or s is NULL.
 *
 * ged_edit_buf_get    - look up entry by path; returns NULL if not found
 * ged_edit_buf_set    - store/replace entry (takes ownership of s)
 * ged_edit_buf_promote- serialise es_int to disk, remove entry; returns OK/ERROR
 * ged_edit_buf_abandon- call rt_edit_destroy(), remove entry (no disk write)
 * ged_edit_buf_flush  - promote command-selected entries to disk
 */
GED_EXPORT extern struct rt_edit *ged_edit_buf_get(struct ged *gedp, const struct db_full_path *dfp);
GED_EXPORT extern void            ged_edit_buf_set(struct ged *gedp, const struct db_full_path *dfp, struct rt_edit *s);
GED_EXPORT extern int             ged_edit_buf_promote(struct ged *gedp, const struct db_full_path *dfp);
GED_EXPORT extern void            ged_edit_buf_abandon(struct ged *gedp, const struct db_full_path *dfp);
GED_EXPORT extern void            ged_edit_buf_flush(struct ged *gedp);
GED_EXPORT extern void            ged_edit_buf_notify_update(struct ged *gedp, const struct db_full_path *dfp, int command_id);
GED_EXPORT extern void            ged_edit_buf_notify_checkpoint(struct ged *gedp, const struct db_full_path *dfp);
GED_EXPORT extern void            ged_edit_buf_notify_revert(struct ged *gedp, const struct db_full_path *dfp);
GED_EXPORT extern void            ged_edit_sessions_database_close_private(struct ged *gedp);
GED_EXPORT extern void            ged_edit_sessions_close_private(struct ged *gedp);

__END_DECLS

#endif /* LIBGED_GED_PRIVATE_H */

/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
