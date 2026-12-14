/*        S I M _ A N I M A T E _ F O R M A T . C P P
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
/** @file sim_animate_format.cpp
 *
 * Animation output format selection for the simulate GED command.
 */

#include "common.h"

#include "bu/path.h"
#include "bu/str.h"
#include "bu/vls.h"

#include "sim_animate.hpp"

namespace simulate
{


icv_anim_format_t
animationFormat(const std::string &path)
{
    struct bu_vls extension = BU_VLS_INIT_ZERO;
    icv_anim_format_t format = ICV_ANIM_UNKNOWN;

    if (bu_path_component(&extension, path.c_str(), BU_PATH_EXT)) {
	const char *ext = bu_vls_cstr(&extension);
	if (BU_STR_EQUIV(ext, "png") || BU_STR_EQUIV(ext, "apng"))
	    format = ICV_ANIM_APNG;
	else if (BU_STR_EQUIV(ext, "avi") || BU_STR_EQUIV(ext, "mjpg"))
	    format = ICV_ANIM_MJPG;
	else if (BU_STR_EQUIV(ext, "gif"))
	    format = ICV_ANIM_GIF;
    }

    bu_vls_free(&extension);
    return format;
}


} /* namespace simulate */


// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
