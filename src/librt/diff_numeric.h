/*                     D I F F _ N U M E R I C . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#ifndef LIBRT_DIFF_NUMERIC_H
#define LIBRT_DIFF_NUMERIC_H

#include "common.h"
#include "bn/tol.h"

__BEGIN_DECLS
/* Compare complete numeric scalars or XYZ triples without rounding away edits. */
extern int diff_numeric_equal(const char *left, const char *right, const struct bn_tol *tol);
__END_DECLS

#endif /* LIBRT_DIFF_NUMERIC_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
