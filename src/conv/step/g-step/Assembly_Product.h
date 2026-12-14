/*                 Assembly_Product.h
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
/** @file step/Assembly_Product.h
 *
 */

#ifndef ASSEMBLY_PRODUCT_H
#define ASSEMBLY_PRODUCT_H

#include "AP_Common.h"

STEPentity *
Create_AXIS2_PLACEMENT_3D(fastf_t pt_x, fastf_t pt_y, fastf_t pt_z,
    fastf_t d1_x, fastf_t d1_y, fastf_t d1_z,
    fastf_t d2_x, fastf_t d2_y, fastf_t d2_z,
    Registry *registry, InstMgr *instance_list);

/** Emit the union-only assembly occurrences represented by dp's exact
 * combination tree.  Returns false if the tree cannot be represented without
 * changing its semantics or if any occurrence could not be emitted. */
bool Add_Assembly_Product(struct directory *dp,
                          struct db_i *dbip,
                          AP203_Contents *sc);

#endif /* ASSEMBLY_PRODUCT_H */
/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
