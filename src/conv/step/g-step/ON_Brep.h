/*                 ON_Brep.h
 * BRL-CAD
 *
 * Copyright (c) 2013-2026 United States Government as represented by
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
 */
/** @file step/ON_Brep.h
 *
 */

#ifndef ON_BREP_H
#define ON_BREP_H

#include "AP_Common.h"

#include <string>

struct ON_Brep_Info_AP203 {
    Registry *registry;
    InstMgr *instance_list;
    int split_closed;
    std::vector<STEPentity *> cartesian_pnts;
    std::vector<STEPentity *> vertex_pnts;
    std::vector<STEPentity *> vectors;
    std::vector<STEPentity *> directions;
    std::vector<STEPentity *> three_dimensional_curves;
    STEPentity *parameter_context = nullptr;
    std::vector<STEPentity *> edge_curves;
    std::vector<STEPentity *> oriented_edges;
    std::vector<STEPentity *> edge_loops;
    std::vector<STEPentity *> inner_bounds;
    std::vector<STEPentity *> outer_bounds;
    std::vector<STEPentity *> surfaces;
    std::vector<STEPentity *> faces;
    std::vector<STEPentity *> shells;
    std::vector<STEPentity *> oriented_shells;
    std::vector<STEPentity *> items;
    STEPentity *advanced_brep;

    std::map<STEPentity*, GenericAggregate * > surf_genagg;
    std::map<STEPentity*, std::vector<std::vector<STEPentity *> > > surface_cv;
};

void ON_3dPoint_to_Cartesian_point(ON_3dPoint *inpnt, STEPentity *step_pnt);
void ON_3dVector_to_Direction(ON_3dVector *invect, STEPentity *step_direction);

STEPentity *ON_NurbsCurve_to_STEP(const ON_NurbsCurve &curve, ON_Brep_Info_AP203 *info);
bool STEP_spline_knots(STEPentity *spline, const char *multiplicities, const char *knots,
	int order, int cv_count, const double *values, bool unit_span);
ON_Interval STEP_surface_domain(const ON_NurbsSurface &surface, int dir);
void ON_NurbsSurfaceCV_Finalize_GenericAggregates(ON_Brep_Info_AP203 *info);
bool ON_NurbsSurface_to_STEP(ON_NurbsSurface *n_surface, ON_Brep_Info_AP203 *info, int i);

bool ON_BRep_to_STEP(struct directory *dp, ON_Brep *brep, AP203_Contents *sc,
        STEPentity **brep_shape, STEPentity **brep_product, std::vector<STEPentity *> &items,
	bool create_product = true, std::string *diagnostic = NULL);

#endif /* ON_BREP_H */

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
