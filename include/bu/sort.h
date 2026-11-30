/*                         S O R T . H
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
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

#ifndef BU_SORT_H
#define BU_SORT_H

#include "common.h"

#include <stddef.h> /* for size_t */

#include "bu/defines.h"

__BEGIN_DECLS

/** @addtogroup bu_sort
 *
 * @brief
 * Platform-independent re-entrant version of qsort.
 *
 * Sorts element_count elements of element_size bytes in array in place.  The
 * comparison callback receives pointers to two elements and context, which is
 * passed unchanged for every callback.  It must return a value less than,
 * equal to, or greater than zero when its first element sorts before, equal
 * to, or after its second element, respectively.  The callback must define a
 * consistent ordering; context may be NULL.
 *
 * The sort is not stable, so equivalent elements may be reordered.  For fewer
 * than two elements, this function does nothing and does not access array or
 * compare.  Otherwise array and compare must be non-NULL, element_size must
 * be non-zero, and array must describe element_count contiguous writable
 * elements.
 *
 */
/** @{ */
/** @file bu/sort.h */

BU_EXPORT extern void bu_sort(void *array, size_t element_count,
			      size_t element_size,
			      int (*compare)(const void *left, const void *right,
				     void *context),
			      void *context);


/** @} */

__END_DECLS

#endif  /* BU_SORT_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
