/*                      T R I M . H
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

#ifndef LIBGED_BOT_TRIM_H
#define LIBGED_BOT_TRIM_H

#include "common.h"
#include "rt/db_internal.h"
#include "rt/geom.h"

inline bool
ged_bot_is_plate(const rt_bot_internal &bot)
{
    return bot.mode == RT_BOT_PLATE || bot.mode == RT_BOT_PLATE_NOCOS;
}

// Return the number of skipped degenerate faces. An empty selection leaves
// output unpopulated. The caller owns output, including on exceptions.
size_t ged_bot_trim(rt_db_internal &output, const rt_bot_internal &plate,
	const rt_bot_internal &operand, bool inside);

#endif
