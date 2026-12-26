/*                    C O B B _ E D I T . C P P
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
/** @file cobb_edit.cpp
 *
 * Regression test and APNG animation generator for manifold-preserving NURBS
 * control-vertex editing on the 6-patch rational bicubic Cobb sphere.
 *
 * Renders shaded+wireframe swrast views at each edit step, asserts
 * ON_Brep::IsValid() && ON_Brep::IsSolid() throughout, and writes an APNG
 * animation via libicv.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "bu.h"
#include "icv.h"
#include "icv/anim.h"
#include "rt/geom.h"
#define DM_WITH_RT
#include "dm.h"
#include "ged.h"
#include "ged/scene.h"

#define ADIFF_THRES 0.99

extern "C" void dm_refresh(struct ged *gedp);
extern "C" void scene_clear(struct ged *gedp);
extern "C" int unpack_apng(const char *src_dir, const char *apng_name, const char *out_dir, const char *prefix);
extern "C" int img_cmp(int id, struct ged *gedp, const char *cdir, bool clear_scene, bool clear_image, int soft_fail, fastf_t approximate_check, const char *clear_root, const char *img_root);

static bool
verify_cobb_manifold(struct ged *gedp, const char *solid_name, int step)
{
    struct directory *dp = db_lookup(gedp->dbip, solid_name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL) {
	bu_log("Step %d: could not find %s\n", step, solid_name);
	return false;
    }
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) != ID_BREP) {
	bu_log("Step %d: could not read %s as ID_BREP\n", step, solid_name);
	rt_db_free_internal(&intern);
	return false;
    }
    const auto *bip = static_cast<const struct rt_brep_internal *>(intern.idb_ptr);
    ON_wString wlog;
    ON_TextLog tlog(wlog);
    const bool valid = bip && bip->brep && bip->brep->IsValid(&tlog);
    const bool solid = valid && bip->brep->IsSolid();
    double max_seam_gap = 0.0;
    int worst_edge = -1;
    if (valid && bip->brep) {
	const ON_Brep &b = *bip->brep;
	for (int ei = 0; ei < b.m_E.Count(); ++ei) {
	    const ON_BrepEdge &e = b.m_E[ei];
	    if (e.m_ti.Count() != 2)
		continue;
	    const ON_BrepTrim &t0 = b.m_T[e.m_ti[0]];
	    const ON_BrepTrim &t1 = b.m_T[e.m_ti[1]];
	    const ON_Surface *s0 = t0.SurfaceOf();
	    const ON_Surface *s1 = t1.SurfaceOf();
	    if (!s0 || !s1)
		continue;
	    for (int k = 0; k <= 10; ++k) {
		const double f = static_cast<double>(k) / 10.0;
		const double p0 = t0.Domain().ParameterAt(t0.m_bRev3d ? (1.0 - f) : f);
		const double p1 = t1.Domain().ParameterAt(t1.m_bRev3d ? (1.0 - f) : f);
		ON_3dPoint uv0, uv1, q0, q1;
		if (t0.EvPoint(p0, uv0) && t1.EvPoint(p1, uv1) &&
			s0->EvPoint(uv0.x, uv0.y, q0) && s1->EvPoint(uv1.x, uv1.y, q1)) {
		    const double g = q0.DistanceTo(q1);
		    if (g > max_seam_gap) {
			max_seam_gap = g;
			worst_edge = ei;
		    }
		}
	    }
	}
    }
    if (!valid || !solid || max_seam_gap > 0.005) {
	ON_String slog(wlog);
	bu_log("Step %d: %s manifold check failed (valid=%d, solid=%d, max_seam_gap=%.6g on E[%d]): %s\n",
		step, solid_name, valid ? 1 : 0, solid ? 1 : 0,
		max_seam_gap, worst_edge, slog.Array() ? slog.Array() : "");
    }
    rt_db_free_internal(&intern);
    return valid && solid && max_seam_gap <= 0.005;
}

static bool
find_front_boundary_cv(struct ged *gedp, const char *solid_name,
	const ON_3dVector &dir, bool want_corner,
	int &out_face, int &out_i, int &out_j, int &out_nu, int &out_nv,
	ON_3dVector &out_radial)
{
    struct directory *dp = db_lookup(gedp->dbip, solid_name, LOOKUP_QUIET);
    if (dp == RT_DIR_NULL)
	return false;
    struct rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (rt_db_get_internal(&intern, dp, gedp->dbip, NULL) != ID_BREP) {
	rt_db_free_internal(&intern);
	return false;
    }
    const auto *bip = static_cast<const struct rt_brep_internal *>(intern.idb_ptr);
    const ON_Brep *brep = bip ? bip->brep : nullptr;
    bool found = false;
    double best_dot = -1.0e9;
    if (brep) {
	for (int fi = 0; fi < brep->m_F.Count(); ++fi) {
	    const ON_NurbsSurface *ns =
		dynamic_cast<const ON_NurbsSurface *>(brep->m_F[fi].SurfaceOf());
	    if (!ns)
		continue;
	    const int nu = ns->CVCount(0);
	    const int nv = ns->CVCount(1);
	    for (int i = 0; i < nu; ++i) {
		for (int j = 0; j < nv; ++j) {
		    const bool on_u = (i == 0 || i == nu - 1);
		    const bool on_v = (j == 0 || j == nv - 1);
		    if (want_corner) {
			if (!(on_u && on_v))
			    continue;
		    } else {
			if (!((on_u && j == nv / 2) || (on_v && i == nu / 2)))
			    continue;
		    }
		    ON_3dPoint pt;
		    if (!ns->GetCV(i, j, pt))
			continue;
		    ON_3dVector v(pt.x, pt.y, pt.z);
		    if (!v.Unitize())
			continue;
		    const double d = ON_DotProduct(v, dir);
		    if (d > best_dot) {
			best_dot = d;
			out_face = brep->m_F[fi].m_si;
			out_i = i;
			out_j = j;
			out_nu = nu;
			out_nv = nv;
			out_radial = v;
			found = true;
		    }
		}
	    }
	}
    }
    rt_db_free_internal(&intern);
    return found;
}

static bool
render_cobb_view(struct ged *gedp, int az, int el)
{
    scene_clear(gedp);

    const char *draw_av[] = {"draw", "-m1", "cobb.r", NULL};
    if (ged_exec_draw(gedp, 3, draw_av) != BRLCAD_OK) {
	bu_log("draw -m1 cobb.r failed: %s\n", bu_vls_cstr(gedp->ged_result_str));
	return false;
    }

    char az_str[32], el_str[32];
    snprintf(az_str, sizeof(az_str), "%d", az);
    snprintf(el_str, sizeof(el_str), "%d", el);
    const char *ae_av[] = {"ae", az_str, el_str, NULL};
    ged_exec_ae(gedp, 3, ae_av);

    const char *size_av[] = {"size", "3.8", NULL};
    ged_exec_size(gedp, 2, size_av);

    const char *center_av[] = {"center", "0", "0", "0", NULL};
    ged_exec_center(gedp, 4, center_av);

    dm_refresh(gedp);
    return true;
}

static icv_image_t *
grab_current_frame(struct ged *gedp, const char *tmp_png)
{
    const char *grab_av[] = {"screengrab", tmp_png, NULL};
    if (ged_exec_screengrab(gedp, 2, grab_av) != BRLCAD_OK) {
	bu_log("screengrab %s failed: %s\n", tmp_png, bu_vls_cstr(gedp->ged_result_str));
	return NULL;
    }

    icv_image_t *img = icv_read(tmp_png, BU_MIME_IMAGE_PNG, 0, 0);
    bu_file_delete(tmp_png);
    return img;
}

static bool
image_has_content(const icv_image_t *img)
{
    if (!img || !img->data || img->width == 0 || img->height == 0)
	return false;
    const size_t n = img->width * img->height * img->channels;
    double min_v = img->data[0];
    double max_v = img->data[0];
    for (size_t i = 1; i < n; ++i) {
	if (img->data[i] < min_v) min_v = img->data[i];
	if (img->data[i] > max_v) max_v = img->data[i];
    }
    return (max_v - min_v) > 0.05;
}

int
main(int argc, const char *argv[])
{
    bu_setprogname(argv[0]);

    const char *brep_cobb_exe = NULL;
    const char *ctrl_dir = NULL;
    const char *apng_out = NULL;
    int soft_fail = 0;
    int keep_files = 0;

    struct bu_opt_desc d[6];
    BU_OPT(d[0], "b", "brep-cobb", "path", &bu_opt_str, &brep_cobb_exe, "Path to brep_cobb generator executable");
    BU_OPT(d[1], "c", "control-dir", "dir", &bu_opt_str, &ctrl_dir, "Directory containing control cobb_edit.apng for visual comparison");
    BU_OPT(d[2], "o", "output", "path", &bu_opt_str, &apng_out, "Output APNG animation file path");
    BU_OPT(d[3], "s", "soft-fail", "", NULL, &soft_fail, "Continue testing if a visual comparison fails");
    BU_OPT(d[4], "k", "keep", "", NULL, &keep_files, "Keep temporary database and generated frame PNGs");
    BU_OPT_NULL(d[5]);

    argc--; argv++;
    struct bu_vls opt_msg = BU_VLS_INIT_ZERO;
    int opt_ret = bu_opt_parse(&opt_msg, argc, argv, d);
    if (opt_ret < 0) {
	bu_log("Option parse error: %s\n", bu_vls_cstr(&opt_msg));
	bu_vls_free(&opt_msg);
	return EXIT_FAILURE;
    }
    bu_vls_free(&opt_msg);

    if (!brep_cobb_exe) {
	bu_log("Usage: ged_test_cobb_edit -b <path/to/brep_cobb> [-c <ctrl_dir>] [-o <out.apng>]\n");
	return EXIT_FAILURE;
    }

    char lcache[MAXPATHLEN] = {0};
    if (ctrl_dir) {
	bu_dir(lcache, MAXPATHLEN, BU_DIR_CURR, "ged_cobb_edit_test_cache", NULL);
	bu_mkdir(lcache);
	if (unpack_apng(ctrl_dir, "cobb_edit.apng", lcache, "cobb_edit") != 0) {
	    bu_log("Failed to unpack control APNG from %s\n", ctrl_dir);
	    return EXIT_FAILURE;
	}
    }

    const std::string db_path = "cobb_edit_tmp.g";
    const std::string tmp_png = "cobb_edit_frame_tmp.png";
    bu_file_delete(db_path.c_str());

    /* Generate canonical 6-patch rational bicubic Cobb unit sphere. */
    struct bu_process *p = NULL;
    const char *gen_av[] = {brep_cobb_exe, db_path.c_str(), NULL};
    bu_process_create(&p, gen_av, BU_PROCESS_HIDE_WINDOW | BU_PROCESS_OUT_EQ_ERR);
    if (!p) {
	bu_log("Failed to launch %s\n", brep_cobb_exe);
	return EXIT_FAILURE;
    }
    char pbuf[256];
    while (bu_process_read_n(p, BU_PROCESS_STDOUT, sizeof(pbuf), pbuf) > 0) {}
    if (bu_process_wait_n(&p, 30000) != 0) {
	bu_log("Failed to generate Cobb sphere with %s\n", brep_cobb_exe);
	return EXIT_FAILURE;
    }

    bu_setenv("DM_SWRAST", "1", 1);
    struct ged *gedp = ged_open("db", db_path.c_str(), 1);
    if (!gedp) {
	bu_log("Failed to open %s\n", db_path.c_str());
	bu_file_delete(db_path.c_str());
	return EXIT_FAILURE;
    }

    ged_scene_initialize(gedp);

    const char *dm_av[] = {"dm", "attach", "swrast", "SW", NULL};
    if (ged_exec_dm(gedp, 4, dm_av) != BRLCAD_OK) {
	bu_log("Failed to attach swrast display manager\n");
	ged_close(gedp);
	bu_file_delete(db_path.c_str());
	return EXIT_FAILURE;
    }

    struct bview *v = gedp->ged_gvp;
    struct dm *dmp = (struct dm *)v->dmp;
    const uint32_t img_size = 512;
    dm_set_width(dmp, img_size);
    dm_set_height(dmp, img_size);
    dm_configure_win(dmp, 0);
    dm_set_zbuffer(dmp, 1);
    dm_set_light(dmp, 1);
    dm_set_bg(dmp, 24, 28, 36, 24, 28, 36);
    fastf_t windowbounds[6] = {-1, 1, -1, 1, -100, 100};
    dm_set_win_bounds(dmp, windowbounds);

    /* Ensure view is ready for shaded B-Rep rendering. */
    const char *view_av[] = {"view", "size", "3.4", NULL};
    ged_exec_view(gedp, 3, view_av);

    icv_anim_t *anim = NULL;
    if (apng_out) {
	anim = icv_anim_create(ICV_ANIM_APNG, img_size, img_size, 12);
	if (!anim) {
	    bu_log("Failed to create APNG animation object\n");
	    ged_close(gedp);
	    bu_file_delete(db_path.c_str());
	    return EXIT_FAILURE;
	}
    }

    /* Fixed camera looking directly at a front 3-patch corner and its three
     * radiating seams so every deformation is immediately clear. */
    constexpr int view_az = 35;
    constexpr int view_el = 25;
    int cmp_failures = 0;

    auto record_frame = [&](int step) -> bool {
	if (!verify_cobb_manifold(gedp, "cobb.s", step))
	    return false;
	if (!render_cobb_view(gedp, view_az, view_el))
	    return false;
	if (anim) {
	    icv_image_t *img = grab_current_frame(gedp, tmp_png.c_str());
	    if (!img || !image_has_content(img)) {
		bu_log("Step %d: captured blank or invalid frame\n", step);
		if (img)
		    icv_destroy(img);
		return false;
	    }
	    const int rc = icv_anim_add_frame(anim, img);
	    icv_destroy(img);
	    if (rc != 0) {
		bu_log("Step %d: icv_anim_add_frame failed\n", step);
		return false;
	    }
	}
	if (ctrl_dir) {
	    if (img_cmp(step + 1, gedp, lcache, false, !keep_files, soft_fail,
			ADIFF_THRES, "cobb_edit_clear", "cobb_edit") != BRLCAD_OK) {
		++cmp_failures;
		if (!soft_fail)
		    return false;
	    }
	}
	return true;
    };

    bool ok = true;
    int step = 0;

    /* Frame 0: initial unmodified unit Cobb sphere. */
    ok = ok && record_frame(step++);

    /* Smooth ease-in/ease-out round-trip edit for a group of (i, j) CVs on
     * one face moved together along a common radial direction, then reversed
     * back to restore the original sphere.  Supports both default G0 (local
     * C0 seam stitching) and bilateral G1 smooth seam continuity. */
    auto run_cv_group_roundtrip = [&](int fi,
	    const std::vector<std::pair<int, int>> &cvs,
	    const ON_3dVector &rad, int half_steps, double total_mag,
	    const char *continuity_mode) -> bool {
	char f_s[16], i_s[16], j_s[16], dx_s[32], dy_s[32], dz_s[32];
	snprintf(f_s, sizeof(f_s), "%d", fi);
	char opt_s[64];
	snprintf(opt_s, sizeof(opt_s), "continuity=%s", continuity_mode);

	auto apply_phase = [&](double sign) -> bool {
	    double prev_ease = 0.0;
	    for (int k = 1; k <= half_steps; ++k) {
		const double t = static_cast<double>(k) / half_steps;
		const double ease = 0.5 * (1.0 - std::cos(ON_PI * t));
		const double delta = sign * total_mag * (ease - prev_ease);
		prev_ease = ease;

		snprintf(dx_s, sizeof(dx_s), "%.6f", rad.x * delta);
		snprintf(dy_s, sizeof(dy_s), "%.6f", rad.y * delta);
		snprintf(dz_s, sizeof(dz_s), "%.6f", rad.z * delta);

		for (const auto &cv : cvs) {
		    snprintf(i_s, sizeof(i_s), "%d", cv.first);
		    snprintf(j_s, sizeof(j_s), "%d", cv.second);
		    const char *sel_av[] = {"edit", "-i", "cobb.s", "select_surface_cv", f_s, i_s, j_s, NULL};
		    const char *mov_av[] = {"edit", "-O", opt_s, "cobb.s", "move_surface_cv", dx_s, dy_s, dz_s, NULL};
		    if (ged_exec(gedp, 7, sel_av) != BRLCAD_OK ||
			    ged_exec(gedp, 8, mov_av) != BRLCAD_OK) {
			bu_log("Step %d: edit move_surface_cv (%d,%d) [%s] failed: %s\n",
				step, cv.first, cv.second, continuity_mode,
				bu_vls_cstr(gedp->ged_result_str));
			return false;
		    }
		}
		if (!record_frame(step++))
		    return false;
	    }
	    return true;
	};

	return apply_phase(1.0) && apply_phase(-1.0);
    };

    /* Edit 1 (14 frames, G0 default) & Edit 2 (14 frames, G1 bilateral smooth):
     * same single mid-edge CV pull outward on the same 5x5 patch for a direct
     * apples-to-apples comparison of local C0 stitching vs bilateral G1. */
    {
	int fi = -1, ci = -1, cj = -1, nu = 0, nv = 0;
	ON_3dVector rad(1, 0, 0);
	ok = ok && find_front_boundary_cv(gedp, "cobb.s", ON_3dVector(0.85, 0.35, 0.35), false, fi, ci, cj, nu, nv, rad);
	ok = ok && run_cv_group_roundtrip(fi, {{ci, cj}}, rad, 7, 0.55, "g0");
	ok = ok && run_cv_group_roundtrip(fi, {{ci, cj}}, rad, 7, 0.55, "g1");
    }

    /* Edit 3 (14 frames, G1 bilateral smooth): single 3-patch corner CV pull
     * outward at the front junction. */
    {
	int fi = -1, ci = -1, cj = -1, nu = 0, nv = 0;
	ON_3dVector rad(1, 0, 0);
	ok = ok && find_front_boundary_cv(gedp, "cobb.s", ON_3dVector(0.65, 0.55, 0.52), true, fi, ci, cj, nu, nv, rad);
	ok = ok && run_cv_group_roundtrip(fi, {{ci, cj}}, rad, 7, 0.45, "g1");
    }

    /* Edit 4 (16 frames, G0 default): 1x3 seam-edge CV strip moved together to
     * form a crisp localized ridge. */
    {
	int fi = -1, ci = -1, cj = -1, nu = 0, nv = 0;
	ON_3dVector rad(1, 0, 0);
	ok = ok && find_front_boundary_cv(gedp, "cobb.s", ON_3dVector(0.85, 0.35, 0.35), false, fi, ci, cj, nu, nv, rad);
	std::vector<std::pair<int, int>> strip;
	if (ok) {
	    if ((ci == 0 || ci == nu - 1) && cj > 0 && cj < nv - 1) {
		strip = {{ci, cj - 1}, {ci, cj}, {ci, cj + 1}};
	    } else if ((cj == 0 || cj == nv - 1) && ci > 0 && ci < nu - 1) {
		strip = {{ci - 1, cj}, {ci, cj}, {ci + 1, cj}};
	    } else {
		strip = {{ci, cj}};
	    }
	    ok = run_cv_group_roundtrip(fi, strip, rad, 8, 0.32, "g0");
	}
    }

    /* Edit 5 (16 frames, G1 bilateral smooth): 2x2 corner-grid CV block pushed
     * inward to sculpt a smooth corner dimple. */
    {
	int fi = -1, ci = -1, cj = -1, nu = 0, nv = 0;
	ON_3dVector rad(1, 0, 0);
	ok = ok && find_front_boundary_cv(gedp, "cobb.s", ON_3dVector(0.65, 0.55, 0.52), true, fi, ci, cj, nu, nv, rad);
	if (ok) {
	    const int di = (ci == 0) ? 1 : -1;
	    const int dj = (cj == 0) ? 1 : -1;
	    std::vector<std::pair<int, int>> grid = {
		{ci, cj}, {ci + di, cj}, {ci, cj + dj}, {ci + di, cj + dj}
	    };
	    ok = run_cv_group_roundtrip(fi, grid, rad, 8, -0.28, "g1");
	}
    }

    /* Verify the final restored sphere returned close to unit radius. */
    if (ok) {
	struct directory *dp = db_lookup(gedp->dbip, "cobb.s", LOOKUP_QUIET);
	struct rt_db_internal intern;
	RT_DB_INTERNAL_INIT(&intern);
	if (dp != RT_DIR_NULL && rt_db_get_internal(&intern, dp, gedp->dbip, NULL) == ID_BREP) {
	    const auto *bip = static_cast<const struct rt_brep_internal *>(intern.idb_ptr);
	    double max_rad_err = 0.0;
	    if (bip && bip->brep) {
		for (int fi = 0; fi < bip->brep->m_F.Count(); ++fi) {
		    const ON_Surface *s = bip->brep->m_F[fi].SurfaceOf();
		    if (!s)
			continue;
		    for (int iu = 0; iu <= 4; ++iu) {
			for (int iv = 0; iv <= 4; ++iv) {
			    ON_3dPoint pt = s->PointAt(
				    s->Domain(0).ParameterAt(iu * 0.25),
				    s->Domain(1).ParameterAt(iv * 0.25));
			    const double r = ON_3dVector(pt.x, pt.y, pt.z).Length();
			    max_rad_err = std::max(max_rad_err, std::fabs(r - 1.0));
			}
		    }
		}
	    }
	    rt_db_free_internal(&intern);
	    bu_log("Final restored Cobb sphere max radius error: %.6f\n", max_rad_err);
	    if (max_rad_err > 0.05) {
		bu_log("Restored sphere drifted too far from unit radius (%.6f > 0.05)\n", max_rad_err);
		ok = false;
	    }
	}
    }

    if (anim) {
	if (ok) {
	    if (icv_anim_write(anim, apng_out) != 0) {
		bu_log("Failed to write APNG animation to %s\n", apng_out);
		ok = false;
	    }
	}
	icv_anim_destroy(anim);

	/* Verify written APNG round-trips with expected frame count. */
	if (ok) {
	    icv_anim_t *check = icv_anim_read(apng_out);
	    if (!check || icv_anim_num_frames(check) != static_cast<size_t>(step)) {
		bu_log("APNG verification failed for %s (got %zu frames, expected %d)\n",
			apng_out, check ? icv_anim_num_frames(check) : 0, step);
		ok = false;
	    } else {
		bu_log("Wrote verified %zu-frame APNG animation to %s\n",
			icv_anim_num_frames(check), apng_out);
	    }
	    if (check)
		icv_anim_destroy(check);
	}
    }

    if (cmp_failures > 0) {
	bu_log("Visual comparison failed on %d of %d frames\n", cmp_failures, step);
	ok = false;
    }

    ged_close(gedp);
    if (!keep_files) {
	bu_file_delete(db_path.c_str());
	if (ctrl_dir)
	    bu_dirclear(lcache);
    }

    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
