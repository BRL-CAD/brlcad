/*                 B R E P _ S U M M A R Y . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#ifndef LIBGED_BOT_BREP_SUMMARY_H
#define LIBGED_BOT_BREP_SUMMARY_H

#include "common.h"
#include "raytrace.h"
#include "rt/geom.h"

void bot_brep_summary(db_i *db, const directory *input, const char *name,
	const rt_bot_internal &bot, const char *path, double seconds, int argc, const char *const *argv);

#endif
