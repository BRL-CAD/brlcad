/*                     B R E P _ S M O O T H . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file brep_smooth.cpp
 * Check displacement, feature protection, boundary curves and file I/O.
 */
#include "common.h"

#include <cmath>
#include <cstdio>
#include <vector>
#include "bu/app.h"
#include "bu/file.h"
#include "raytrace.h"
#include "brep/refine.h"
#include "rt/geom.h"
#include "wdb.h"
#include "ged.h"


// A shallow fold on a twisted sheet, either internal to one
// piecewise bilinear support or along a sewn edge.
static ON_NurbsSurface
sheet(int first, int last)
{
    ON_NurbsSurface s(3,false,2,2,last-first+1,2);
    s.MakeClampedUniformKnotVector(0,1);
    s.MakeClampedUniformKnotVector(1,1);
    for (int x = first; x <= last; ++x) {
	for (int j = 0; j < 2; ++j) {
	    int y = 2*j-1;
	    s.SetCV(x-first,j,ON_3dPoint(x,y,0.1*std::abs(x)+0.03*x*y));
	}
    }
    return s;
}


static double
jump(const ON_Brep &b)
{
    const auto &a = b.m_F[0];
    if (b.m_F.Count() == 2)
	return (a.NormalAt(1,0.5)-b.m_F[1].NormalAt(0,0.5)).Length();
    ON_3dPoint p;
    ON_3dVector left, right;
    if (!a.EvNormal(1,0.5,p,left,2) || !a.EvNormal(1,0.5,p,right,1))
	return -1;
    return (left-right).Length();
}


static bool
check(const ON_Brep &before, const ON_Brep &after, double limit)
{
    if (!after.IsValid() || after.IsSolid() || before.m_F.Count() != after.m_F.Count() ||
	    before.m_E.Count() != after.m_E.Count() || !(jump(after) >= 0 && jump(after) < jump(before)))
	return false;
    constexpr int steps = 16;
    for (int i = 0; i < before.m_E.Count(); ++i) {
	const auto &edge = before.m_E[i];
	for (int j = 0; j <= steps; ++j) {
	    double t = edge.Domain().ParameterAt(double(j)/steps);
	    if (edge.PointAt(t).DistanceTo(after.m_E[i].PointAt(t)) > ON_ZERO_TOLERANCE)
		return false;
	}
    }
    for (int i = 0; i < before.m_F.Count(); ++i) {
	const auto &f = before.m_F[i];
	for (int u = 0; u <= steps; ++u) {
	    for (int v = 0; v <= steps; ++v) {
		double x = f.Domain(0).ParameterAt(double(u)/steps);
		double y = f.Domain(1).ParameterAt(double(v)/steps);
		bool rim = !u || !v || u == steps || v == steps;
		if (f.PointAt(x,y).DistanceTo(after.m_F[i].PointAt(x,y)) >
			(rim ? ON_ZERO_TOLERANCE : limit))
		    return false;
	    }
	}
    }
    return true;
}


static bool
exercise(ON_Brep &b, bool sewn)
{
    const ON_Brep before(b);
    brep_smooth_result r;
    constexpr double limit = 0.02;
    if (brep_smooth(b,-limit,35,r) || brep_smooth(b,limit,0,r) ||
	    !brep_smooth(b,limit,5,r) || r.interiors || r.joints || !EQUAL(jump(b),jump(before)))
	return false;
    return brep_smooth(b,limit,35,r) && (sewn ? r.joints : r.interiors) == 1 &&
	r.bound > 0 && r.bound <= limit && check(before,b,r.bound);
}


// A protected knot must retain both tangent planes even when a
// neighboring interval of the same surface is being adjusted.
static bool
mixed_fold()
{
    auto s = sheet(-1,2);
    for (int j : {0,1})
	s.SetCV(3,j,ON_3dPoint(2,2*j-1,2));
    brep_patch patch;
    patch.surface = &s;
    ON_Brep b;
    if (!brep_assemble_patches(b,{patch},ON_ZERO_TOLERANCE))
	return false;
    const ON_Brep before(b);
    brep_smooth_result result;
    if (!brep_smooth(b,0.02,35,result) || !result.interiors || !check(before,b,result.bound))
	return false;
    for (int side : {1,2}) {
	ON_3dPoint p,q;
	ON_3dVector n,m;
	if (!s.EvNormal(2,0.5,p,n,side) || !b.m_F[0].EvNormal(2,0.5,q,m,side) ||
		p.DistanceTo(q) > ON_ZERO_TOLERANCE || (n-m).Length() > ON_ZERO_TOLERANCE)
	    return false;
    }
    return true;
}


static bool
commands(struct ged *g, const ON_Brep &before)
{
    const char *preview[] = {"brep","in","smooth","-n","-t","0.02",NULL};
    const char *reject[] = {"brep","in","smooth","-t","0","bad",NULL};
    const char *run[] = {"brep","in","smooth","-t","0.02","out",NULL};
    const char *overwrite[] = {"brep","in","smooth","-t","0.02","in",NULL};
    if (ged_exec(g,6,preview) != BRLCAD_OK || ged_exec(g,6,reject) != BRLCAD_ERROR ||
	    db_lookup(g->dbip,"bad",LOOKUP_QUIET) || ged_exec(g,6,overwrite) != BRLCAD_ERROR ||
	    ged_exec(g,6,run) != BRLCAD_OK || ged_exec(g,6,run) != BRLCAD_ERROR)
	return false;
    for (const char *name : {"in","out"}) {
	auto *dp = db_lookup(g->dbip,name,LOOKUP_NOISY);
	rt_db_internal ip;
	RT_DB_INTERNAL_INIT(&ip);
	if (!dp || rt_db_get_internal(&ip,dp,g->dbip,NULL) != ID_BREP)
	    return false;
	const auto &b = *static_cast<rt_brep_internal *>(ip.idb_ptr)->brep;
	bool ok = BU_STR_EQUAL(name,"in") ? EQUAL(jump(before),jump(b)) : check(before,b,0.02);
	rt_db_free_internal(&ip);
	if (!ok)
	    return false;
    }
    return true;
}


int
main(int, char **argv)
{
    bu_setprogname(argv[0]);
    auto left = sheet(-1,0), right = sheet(0,1), whole = sheet(-1,1);
    std::vector<brep_patch> patches(2);
    patches[0].surface = &left;
    patches[1].surface = &right;
    patches[0].sides[1].push_back({0,1,false});
    patches[1].sides[3].push_back({0,1,true});
    ON_Brep pair, grid;
    if (!brep_assemble_patches(pair,patches,ON_ZERO_TOLERANCE) || !exercise(pair,true))
	return 1;
    patches.assign(1,brep_patch{});
    patches[0].surface = &whole;
    if (!brep_assemble_patches(grid,patches,ON_ZERO_TOLERANCE))
	return 2;
    ON_Brep before(grid);
    if (!exercise(grid,false) || !mixed_fold())
	return 3;

    char path[MAXPATHLEN];
    FILE *fp = bu_temp_file(path,sizeof(path));
    if (!fp)
	return 4;
    fclose(fp);
    auto *db = wdb_fopen(path);
    if (!db)
	return 5;
    bool ok = mk_brep(db,"in",&before) == 0;
    wdb_close(db);
    auto *g = ok ? ged_open("db",path,1) : nullptr;
    ok = g && commands(g,before);
    if (g)
	ged_close(g);
    bu_file_delete(path);
    return ok ? 0 : 6;
}
