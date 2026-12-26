/*                  3 M F _ W R I T E . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 *
 */
/** @file 3mf_write.cpp
 *
 * Write BRL-CAD regions to a 3MF file with lib3mf.  Each region
 * becomes one named mesh object, with its color when it has one.
 *
 */

#include "common.h"

#include <map>
#include <vector>

#include "lib3mf_implicit.hpp"

#include "bu/log.h"
#include "nmg.h"
#include "raytrace.h"
#include "gcv.h"


struct threemf_write_state {
    const struct gcv_opts *gcv_options;
    Lib3MF::PWrapper wrapper;
    Lib3MF::PModel model;
    Lib3MF::PBaseMaterialGroup materials;
    size_t regions_written;
};


static void
nmg_to_3mf(struct nmgregion *r, const struct db_full_path *pathp, struct db_tree_state *tsp, void *client_data)
{
    struct threemf_write_state *pstate = (struct threemf_write_state *)client_data;
    const char *region_name = DB_FULL_PATH_CUR_DIR(pathp)->d_namep;
    std::map<struct vertex *, Lib3MF_uint32> vertex_index;
    std::vector<Lib3MF::sPosition> positions;
    std::vector<Lib3MF::sTriangle> triangles;
    struct shell *s;

    NMG_CK_REGION(r);
    RT_CK_FULL_PATH(pathp);

    nmg_triangulate_model(r->m_p, &rt_vlfree, &pstate->gcv_options->calculational_tolerance);

    for (BU_LIST_FOR(s, shell, &r->s_hd)) {
	struct faceuse *fu;
	for (BU_LIST_FOR(fu, faceuse, &s->fu_hd)) {
	    struct loopuse *lu;
	    if (fu->orientation != OT_SAME)
		continue;
	    for (BU_LIST_FOR(lu, loopuse, &fu->lu_hd)) {
		struct edgeuse *eu;
		Lib3MF::sTriangle tri;
		int corners = 0;
		if (BU_LIST_FIRST_MAGIC(&lu->down_hd) != NMG_EDGEUSE_MAGIC)
		    continue;
		for (BU_LIST_FOR(eu, edgeuse, &lu->down_hd)) {
		    struct vertex *v = eu->vu_p->v_p;
		    /* Store each NMG vertex once, so neighboring
		     * triangles share it and the mesh stays closed. */
		    if (vertex_index.find(v) == vertex_index.end()) {
			Lib3MF::sPosition pos;
			for (int i = 0; i < 3; i++)
			    pos.m_Coordinates[i] = (Lib3MF_single)(v->vg_p->coord[i] * pstate->gcv_options->scale_factor);
			vertex_index[v] = (Lib3MF_uint32)positions.size();
			positions.push_back(pos);
		    }
		    if (corners < 3)
			tri.m_Indices[corners] = vertex_index[v];
		    corners++;
		}
		if (corners == 3)
		    triangles.push_back(tri);
		else
		    bu_log("3MF: skipping a %d-sided loop in %s\n", corners, region_name);
	    }
	}
    }

    if (triangles.empty()) {
	bu_log("3MF: region %s has no triangles, skipped\n", region_name);
	return;
    }

    /* lib3mf reports errors by throwing.  Catch them here so they never
     * pass through db_walk_tree(), which is C code. */
    try {
	Lib3MF::PMeshObject mesh = pstate->model->AddMeshObject();
	mesh->SetName(region_name);
	mesh->SetGeometry(positions, triangles);

	if (tsp->ts_mater.ma_color_valid) {
	    /* Created on first use, so a file without colors gets no
	     * empty material group. */
	    if (!pstate->materials)
		pstate->materials = pstate->model->AddBaseMaterialGroup();
	    Lib3MF::sColor color = pstate->wrapper->FloatRGBAToColor(tsp->ts_mater.ma_color[0], tsp->ts_mater.ma_color[1], tsp->ts_mater.ma_color[2], 1.0f);
	    Lib3MF_uint32 material_id = pstate->materials->AddMaterial(region_name, color);
	    mesh->SetObjectLevelProperty(pstate->materials->GetUniqueResourceID(), material_id);
	}

	pstate->model->AddBuildItem(mesh.get(), pstate->wrapper->GetIdentityTransform());
	pstate->regions_written++;
    } catch (const Lib3MF::ELib3MFException &e) {
	bu_log("3MF: could not add region %s: %s\n", region_name, e.what());
    }
}


static int
threemf_write(struct gcv_context *context, const struct gcv_opts *gcv_options, const void *UNUSED(options_data), const char *dest_path)
{
    struct threemf_write_state state;
    struct gcv_region_end_data gcvwriter;
    struct db_tree_state tree_state;
    struct model *the_model;
    int marching_cubes = (gcv_options->tessellation_algorithm == GCV_TESS_MARCHING_CUBES);

    state.gcv_options = gcv_options;
    state.regions_written = 0;

    try {
	state.wrapper = Lib3MF::CWrapper::loadLibrary();
	state.model = state.wrapper->CreateModel();
	/* .g geometry is always stored in millimeters */
	state.model->SetUnit(Lib3MF::eModelUnit::MilliMeter);
    } catch (const Lib3MF::ELib3MFException &e) {
	bu_log("3MF: could not start lib3mf: %s\n", e.what());
	return 0;
    }

    gcvwriter.write_region = nmg_to_3mf;
    gcvwriter.vlfree = &rt_vlfree;
    gcvwriter.client_data = &state;

    the_model = nmg_mm();
    RT_DBTS_INIT(&tree_state);
    tree_state.ts_tol = &gcv_options->calculational_tolerance;
    tree_state.ts_ttol = &gcv_options->tessellation_tolerance;
    tree_state.ts_m = &the_model;

    (void)db_walk_tree(context->dbip, gcv_options->num_objects, (const char **)gcv_options->object_names,
		       1,
		       &tree_state,
		       0,                  /* take all regions */
		       marching_cubes ? gcv_region_end_mc : gcv_region_end,
		       marching_cubes ? NULL : rt_booltree_leaf_tess,
		       (void *)&gcvwriter);

    nmg_km(the_model);
    rt_vlist_cleanup();

    if (!state.regions_written) {
	bu_log("3MF: no regions converted, nothing written\n");
	return 0;
    }

    try {
	Lib3MF::PWriter writer = state.model->QueryWriter("3mf");
	writer->WriteToFile(dest_path);
    } catch (const Lib3MF::ELib3MFException &e) {
	bu_log("3MF: could not write %s: %s\n", dest_path, e.what());
	return 0;
    }

    bu_log("%zu regions written to %s\n", state.regions_written, dest_path);
    return 1;
}


extern "C"
{
    static const struct gcv_filter gcv_conv_3mf_write = {
	"3MF Writer", GCV_FILTER_WRITE, BU_MIME_MODEL_3MF, NULL,
	NULL, NULL, threemf_write
    };

    static const struct gcv_filter * const filters[] = {&gcv_conv_3mf_write, NULL};

    const struct gcv_plugin gcv_plugin_info_s = {filters};

    COMPILER_DLLEXPORT const struct gcv_plugin *
    gcv_plugin_info()
    {
	return &gcv_plugin_info_s;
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
