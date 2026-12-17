/* BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 2.1.
 */

#ifndef LIBBREP_BOOLEAN_SOURCE_H
#define LIBBREP_BOOLEAN_SOURCE_H

#include "brep.h"

// Temporary diagnostic labels follow the supporting face through a
// split. They describe where the chart came from, not every contributor
// to the final boundary. A null label removes the record.
BREP_EXPORT void brep_boolean_set_face_source(ON_BrepFace &face, const char *label);
BREP_EXPORT const char *brep_boolean_face_source(const ON_BrepFace &face);

inline void
copy_boolean_face_source(ON_BrepFace &dest, const ON_BrepFace &source)
{
    if (const char *label = brep_boolean_face_source(source))
	brep_boolean_set_face_source(dest, label);
}

#endif
