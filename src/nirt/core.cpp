/*                        N I R T . C P P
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
/** @file nirt/core.cpp
 *
 * Implementation of Natalie's Interactive Ray-Tracer (NIRT)
 * core functionality.
 *
 */

/* BRL-CAD includes */
#include "common.h"

#include <algorithm>
#include "../librt/librt_private.h"

#include "nirt_private.h"
#include "nirt_impl.h"

static unsigned int nirt_debug = 0;
#include "./debug_cmd.cpp"


/**************************
 * Internal functionality *
 **************************/

#define nirt_sprint(vls, str) \
    do { \
	if (strchr(str, ' ')) { \
	    bu_vls_printf(vls, "\042%s\042", str); \
	} else { \
	    bu_vls_printf(vls, "%s", str); \
	} \
    } \
while (0)


bool
nirt_core_cmd_str(struct bu_vls *nirt_cmd, struct nirt_core_state *nss)
{
    if (!nirt_cmd || !nss) return false;

    struct bu_vls wstr = BU_VLS_INIT_ZERO;

    bu_vls_printf(&wstr, "#");

    char nirt_exe[MAXPATHLEN] = {0};
    bu_dir(nirt_exe, MAXPATHLEN, BU_DIR_BIN, "nirt", BU_DIR_EXT, NULL);

    nirt_sprint(&wstr, nirt_exe);
    bu_vls_printf(&wstr, " -s ");
    nirt_sprint(&wstr, nss->i->dbip->dbi_filename);

    for (size_t ui = 0; ui < nss->i->active_paths.size(); ui++) {
	const char *o = nss->i->active_paths[ui].c_str();
	bu_vls_printf(&wstr, " ");
	nirt_sprint(&wstr, o);
    }

    if (bu_vls_strlen(&nss->nirt_format_file)) {
	bu_vls_printf(&wstr, " -f ");
	nirt_sprint(&wstr, bu_vls_cstr(&nss->nirt_format_file));
    }

    bu_vls_printf(&wstr, " -e \042");

    /* Make sure the units match */
    bu_vls_printf(&wstr, "units %s;", bu_units_string(nss->i->local2base));

    std::string xyz_x = _nirt_core_dbl_to_str(nss->i->vals->orig[X], 0);
    std::string xyz_y = _nirt_core_dbl_to_str(nss->i->vals->orig[Y], 0);
    std::string xyz_z = _nirt_core_dbl_to_str(nss->i->vals->orig[Z], 0);
    bu_vls_printf(&wstr, "xyz %s %s %s;", xyz_x.c_str(), xyz_y.c_str(), xyz_z.c_str());

    std::string dir_x = _nirt_core_dbl_to_str(nss->i->vals->dir[X], 0);
    std::string dir_y = _nirt_core_dbl_to_str(nss->i->vals->dir[Y], 0);
    std::string dir_z = _nirt_core_dbl_to_str(nss->i->vals->dir[Z], 0);
    bu_vls_printf(&wstr, "dir %s %s %s;", dir_x.c_str(), dir_y.c_str(), dir_z.c_str());

    bu_vls_printf(&wstr, "s;q\042");

    bu_vls_printf(nirt_cmd, "%s", bu_vls_cstr(&wstr));

    bu_vls_free(&wstr);
    return true;
}


void nirt_core_msg(struct nirt_core_state *nss, const char *fmt, ...)
{
    va_list ap;
    if (nss->i->h_msg) {
	struct bu_vls *vls = nss->i->msg;
	BU_CK_VLS(vls);
	va_start(ap, fmt);
	bu_vls_vprintf(vls, fmt, ap);
	va_end(ap);
	(*nss->i->h_msg)(nss, nss->i->u_data);
	bu_vls_trunc(vls, 0);
    }
}


void nirt_core_out(struct nirt_core_state *nss, const char *fmt, ...)
{
    va_list ap;
    if (nss->i->h_out) {
	struct bu_vls *vls = nss->i->out;
	BU_CK_VLS(vls);
	va_start(ap, fmt);
	bu_vls_vprintf(vls, fmt, ap);
	va_end(ap);
	(*nss->i->h_out)(nss, nss->i->u_data);
	bu_vls_trunc(vls, 0);
    }
}


void nirt_core_err(struct nirt_core_state *nss, const char *fmt, ...)
{
    va_list ap;
    if (nss->i->h_err){
	struct bu_vls *vls = nss->i->err;
	BU_CK_VLS(vls);
	va_start(ap, fmt);
	bu_vls_vprintf(vls, fmt, ap);
	va_end(ap);
	(*nss->i->h_err)(nss, nss->i->u_data);
	bu_vls_trunc(vls, 0);
    }
}


void nirt_core_debug_log(struct nirt_core_state *nss, int flag, const char *fmt, ...)
{
    va_list ap;
    if ((nirt_debug & flag) && nss->i->h_err) {
        struct bu_vls *vls = nss->i->err;
	BU_CK_VLS(vls);
	va_start(ap, fmt);
	bu_vls_vprintf(vls, fmt, ap);
	va_end(ap);
	(*nss->i->h_err)(nss, nss->i->u_data);
	bu_vls_trunc(vls, 0);
    }
}


size_t
_nirt_core_find_first_unescaped(std::string &s, const char *keys, size_t offset)
{
    size_t off = offset;
    int done = 0;
    size_t candidate = std::string::npos;
    while (!done) {
	candidate = s.find_first_of(keys, off);
	if (!candidate || candidate == std::string::npos) return candidate;
	if (s.at(candidate - 1) == '\\') {
	    off = candidate + 1;
	} else {
	    done = 1;
	}
    }
    return candidate;
}


size_t
_nirt_core_find_first_unquoted(std::string &ts, const char *key, size_t offset)
{
    size_t q_start, q_end, pos;
    std::string s = ts;
    /* Start by initializing the position markers for quoted substrings. */
    q_start = _nirt_core_find_first_unescaped(s, "\042", offset);
    q_end = (q_start != std::string::npos) ? _nirt_core_find_first_unescaped(s, "\042", q_start + 1) : std::string::npos;

    pos = offset;
    while ((pos = s.find(key, pos)) != std::string::npos) {
	/* If we're inside matched quotes, only an un-escaped quote char means
	 * anything */
	if (q_end != std::string::npos && pos > q_start && pos < q_end) {
	    pos = q_end + 1;
	    q_start = _nirt_core_find_first_unescaped(s, "\042", q_end + 1);
	    q_end = (q_start != std::string::npos) ? _nirt_core_find_first_unescaped(s, "'\042", q_start + 1) : std::string::npos;
	    continue;
	}
	break;
    }
    return pos;
}


void
_nirt_core_trim_whitespace(std::string &s)
{
    size_t ep = s.find_last_not_of(" \t\n\v\f\r");
    size_t sp = s.find_first_not_of(" \t\n\v\f\r");
    if (sp == std::string::npos) {
	s.clear();
	return;
    }
    s = s.substr(sp, ep-sp+1);
}


std::vector<std::string>
_nirt_core_string_split(std::string s)
{
    std::vector<std::string> substrs;
    std::string lstr = s;
    size_t pos = 0;
    while ((pos = _nirt_core_find_first_unquoted(lstr, ",", 0)) != std::string::npos) {
	std::string ss = lstr.substr(0, pos);
	_nirt_core_trim_whitespace(ss);
	substrs.push_back(ss);
	lstr.erase(0, pos + 1);
    }
    substrs.push_back(lstr);
    return substrs;
}


int
_nirt_core_digits(fastf_t ftol)
{
    int tol = 1;
    fastf_t tt = ftol;

    if (tt < SMALL_FASTF)
	return 1;

    while (tt < 1 && tol < 17) {
	tol++;
	tt = tt * 10;
    }
    return tol;
}


std::string
_nirt_core_dbl_to_str(double d, size_t p)
{
    size_t prec = (p) ? p : std::numeric_limits<double>::max_digits10;
    //bu_log("prec: %zu\n",prec);
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(prec) << d;
    std::string sd = ss.str();
    //bu_log("sd: %s\n", sd.c_str());
    return sd;
}


double
_nirt_core_str_to_dbl(std::string s, size_t p)
{
    double d;
    size_t prec = (p) ? p : std::numeric_limits<double>::max_digits10;
    std::stringstream ss(s);
    ss >> std::setprecision(prec) >> std::fixed >> d;
    //bu_log("str   : %s\ndbl   : %.17f\n", s.c_str(), d);
    return d;
}


int
_nirt_core_str_to_int(std::string s)
{
    int i;
    std::stringstream ss(s);
    ss >> i;
    return i;
}


/********************************
 * Conversions and Calculations *
 ********************************/

static fastf_t
d_calc(struct nirt_core_state *nss, point_t p)
{
    fastf_t ar = nss->i->vals->a * DEG2RAD;
    fastf_t er = nss->i->vals->e * DEG2RAD;
    return p[X] * cos(er) * cos(ar) + p[Y] * cos(er) * sin(ar) + p[Z] * sin(er);
}


static fastf_t
h_calc(struct nirt_core_state *nss, point_t p)
{
    fastf_t ar = nss->i->vals->a * DEG2RAD;
    return p[X] * (-sin(ar)) + p[Y] * cos(ar);
}


static fastf_t
v_calc(struct nirt_core_state *nss, point_t p)
{
    fastf_t ar = nss->i->vals->a * DEG2RAD;
    fastf_t er = nss->i->vals->e * DEG2RAD;
    return p[X] * (-sin(er)) * cos(ar) + p[Y] * (-sin(er)) * sin(ar) + p[Z] * cos(er);
}


static void _nirt_core_grid2targ(struct nirt_core_state *nss)
{
    double ar = nss->i->vals->a * DEG2RAD;
    double er = nss->i->vals->e * DEG2RAD;
    nss->i->vals->orig[X] = - nss->i->vals->h * sin(ar) - nss->i->vals->v * cos(ar) * sin(er) + nss->i->vals->d_orig * cos(ar) * cos(er);
    nss->i->vals->orig[Y] =   nss->i->vals->h * cos(ar) - nss->i->vals->v * sin(ar) * sin(er) + nss->i->vals->d_orig * sin(ar) * cos(er);
    nss->i->vals->orig[Z] =   nss->i->vals->v * cos(er) + nss->i->vals->d_orig * sin(er);
}


void _nirt_core_targ2grid(struct nirt_core_state *nss)
{
    double ar = nss->i->vals->a * DEG2RAD;
    double er = nss->i->vals->e * DEG2RAD;
    nss->i->vals->h = - nss->i->vals->orig[X] * sin(ar) + nss->i->vals->orig[Y] * cos(ar);
    nss->i->vals->v = - nss->i->vals->orig[X] * cos(ar) * sin(er) - nss->i->vals->orig[Y] * sin(er) * sin(ar) + nss->i->vals->orig[Z] * cos(er);
    nss->i->vals->d_orig =   nss->i->vals->orig[X] * cos(er) * cos(ar) + nss->i->vals->orig[Y] * cos(er) * sin(ar) + nss->i->vals->orig[Z] * sin(er);
}


void _nirt_core_dir2ae(struct nirt_core_state *nss)
{
    int zeroes = ZERO(nss->i->vals->dir[Y]) && ZERO(nss->i->vals->dir[X]);
    double square = sqrt(nss->i->vals->dir[X] * nss->i->vals->dir[X] + nss->i->vals->dir[Y] * nss->i->vals->dir[Y]);

    nss->i->vals->a = zeroes ? 0.0 : atan2 (-(nss->i->vals->dir[Y]), -(nss->i->vals->dir[X])) / DEG2RAD;
    nss->i->vals->e = atan2(-(nss->i->vals->dir[Z]), square) / DEG2RAD;
}


static void _nirt_core_ae2dir(struct nirt_core_state *nss)
{
    vect_t dir;
    double ar = nss->i->vals->a * DEG2RAD;
    double er = nss->i->vals->e * DEG2RAD;

    dir[X] = -cos(ar) * cos(er);
    dir[Y] = -sin(ar) * cos(er);
    dir[Z] = -sin(er);
    VUNITIZE(dir);
    VMOVE(nss->i->vals->dir, dir);
}


static double _nirt_core_backout(struct nirt_core_state *nss)
{
    double bov;
    point_t ray_point;
    vect_t diag, dvec, ray_dir, center_bsphere;
    fastf_t bsphere_diameter, dist_to_target, delta;

    if (!nss || !nss->i->backout) return 0.0;

    VMOVE(ray_point, nss->i->vals->orig);
    VMOVE(ray_dir, nss->i->vals->dir);

    VSUB2(diag, nss->i->ap->a_rt_i->mdl_max, nss->i->ap->a_rt_i->mdl_min);
    bsphere_diameter = MAGNITUDE(diag);

    /*
     * calculate the distance from a plane normal to the ray direction
     * through the center of the bounding sphere and a plane normal to
     * the ray direction through the aim point.
     */
    VADD2SCALE(center_bsphere, nss->i->ap->a_rt_i->mdl_max, nss->i->ap->a_rt_i->mdl_min, 0.5);

    dist_to_target = DIST_PNT_PNT(center_bsphere, ray_point);

    VSUB2(dvec, ray_point, center_bsphere);
    VUNITIZE(dvec);
    delta = dist_to_target*VDOT(ray_dir, dvec);

    /*
     * this should put us about a bounding sphere radius in front of
     * the bounding sphere
     */
    bov = bsphere_diameter + delta;

    return bov;
}


static fastf_t
_nirt_core_get_obliq(fastf_t *ray, fastf_t *normal)
{
    fastf_t cos_obl;
    fastf_t obliquity;

    cos_obl = fabs(VDOT(ray, normal) / (MAGNITUDE(normal) * MAGNITUDE(ray)));
    // tolerance added to capture calculation fuzz (within 0.05 degrees)
    if (cos_obl < (1.0 + RT_DOT_TOL)) {
	if (cos_obl > 1)
	    cos_obl = 1;
	obliquity = acos(cos_obl);
    } else {
	fflush(stdout);
	fprintf (stderr,
		 "Warning: Unexpected grazing angle\n"
		 "         cos(obliquity) = %g > 1\n", cos_obl);
	return -1;
    }

    /* convert obliquity to degrees */
    obliquity = fabs(obliquity * RAD2DEG);
    if (obliquity > 90 && obliquity <= 180)
	obliquity = 180 - obliquity;
    else if (obliquity > 180 && obliquity <= 270)
	obliquity = obliquity - 180;
    else if (obliquity > 270 && obliquity <= 360)
	obliquity = 360 - obliquity;

    return obliquity;
}


/********************
 * Raytracing setup *
 ********************/
struct rt_i *
_nirt_core_get_rtip(struct nirt_core_state *nss)
{
    if (!nss || nss->i->dbip == DBI_NULL || nss->i->active_paths.size() == 0) return NULL;

    if (nss->i->use_air) {
	if (nss->i->rtip_air == RTI_NULL) {
	    nss->i->rtip_air = rt_i_create(nss->i->dbip); /* clones dbip, so we can operate on the copy */
	    rt_init_resource(nss->i->res_air, 0, nss->i->rtip_air);
	    nss->i->rtip_air->useair = 1;
	}
	return nss->i->rtip_air;
    }

    if (nss->i->rtip == RTI_NULL) {
	nss->i->rtip = rt_i_create(nss->i->dbip); /* clones dbip, so we can operate on the copy */
	rt_init_resource(nss->i->res, 0, nss->i->rtip);
    }
    return nss->i->rtip;
}


struct resource *
_nirt_core_get_resource(struct nirt_core_state *nss)
{
    if (!nss || nss->i->dbip == DBI_NULL || nss->i->active_paths.size() == 0) return NULL;
    if (nss->i->use_air) return nss->i->res_air;
    return nss->i->res;
}


int
_nirt_core_raytrace_prep(struct nirt_core_state *nss)
{
    int ocnt = 0;
    int acnt = 0;
    std::set<std::string>::iterator s_it;

    /* Based on current settings, pick the particular rtip */
    nss->i->ap->a_rt_i = _nirt_core_get_rtip(nss);
    nss->i->ap->a_resource = _nirt_core_get_resource(nss);

    /* Don't have enough info to prep yet - can happen if we're in a pre "nirt_core_init" state */
    if (!nss->i->ap->a_rt_i) return 0;

    // Prepare C-style arrays for rt prep
    const char **objs = (const char **)bu_calloc(nss->i->active_paths.size() + 1, sizeof(char *), "objs");
    const char **attrs = (const char **)bu_calloc(nss->i->attrs.size() + 1, sizeof(char *), "attrs");
    for (size_t ui = 0; ui < nss->i->active_paths.size(); ui++) {
	const char *o = nss->i->active_paths[ui].c_str();
	objs[ocnt] = o;
	ocnt++;
    }
    objs[ocnt] = NULL;
    for (s_it = nss->i->attrs.begin(); s_it != nss->i->attrs.end(); s_it++) {
	const char *a = (*s_it).c_str();
	attrs[acnt] = a;
	acnt++;
    }
    attrs[acnt] = NULL;
    nirt_core_msg(nss, "Get trees...\n");
    rt_clean(nss->i->ap->a_rt_i);
    if (rt_gettrees_and_attrs(nss->i->ap->a_rt_i, attrs, ocnt, objs, 1)) {
	nirt_core_err(nss, "rt_gettrees() failed\n");
	bu_free(objs, "objs");
	bu_free(attrs, "objs");
	return -1;
    }
    bu_free(objs, "objs");
    bu_free(attrs, "objs");

    nirt_core_msg(nss, "Prepping the geometry...\n");
    rt_prep(nss->i->ap->a_rt_i);
    nirt_core_msg(nss, "%s ", (nss->i->active_paths.size() == 1) ? "Object" : "Objects");
    for (size_t i = 0; i < nss->i->active_paths.size(); i++) {
	if (i == 0) {
	    nirt_core_msg(nss, "'%s'", nss->i->active_paths[i].c_str());
	} else {
	    nirt_core_msg(nss, " '%s'", nss->i->active_paths[i].c_str());
	}
    }
    nirt_core_msg(nss, " processed\n");
    nss->i->need_reprep = 0;
    return 0;
}


/*****************************************
 * Routines to support output formatting *
 *****************************************/

/* Count how many format specifiers we might find in a format string */
static unsigned int
_nirt_core_fmt_sp_cnt(const char *fmt) {
    unsigned int fcnt = 0;
    const char *uos = NULL;
    for (uos = fmt; *(uos + 1) != '\0'; ++uos) {
	if (*uos == '%' && (*(uos + 1) == '%')) continue;
	if (*uos == '%' && (*(uos + 1) != '\0')) {
	    fcnt++;
	}
    }
    return fcnt;
}


/* Validate the width specification portion of the format specifier against
 * the system limits and types supported by NIRT.*/
#define NIRT_PRINTF_FLAGS "-+# "
static int


_nirt_core_fmt_sp_flags_check(struct nirt_core_state *nss, std::string &fmt_sp)
{
    size_t sp = fmt_sp.find_first_of(NIRT_PRINTF_FLAGS);
    size_t ep = fmt_sp.find_last_of(NIRT_PRINTF_FLAGS);
    if (sp == std::string::npos) return 0; // no flags is acceptable
    std::string flags = fmt_sp.substr(sp, ep - sp + 1);
    size_t invalid_char = flags.find_first_not_of(NIRT_PRINTF_FLAGS);
    if (invalid_char != std::string::npos) {
	nirt_core_err(nss, "Error: invalid characters in flags substring (\042%s\042) of format specifier \042%s\042\n", flags.c_str(), fmt_sp.c_str());
	return -1;
    }
    return 0;
}


/* Validate the precision specification portion of the format specifier against
 * the system limits */
#define NIRT_PRINTF_PRECISION "0123456789."
#define NIRT_PRINTF_MAXWIDTH 1000 //Arbitrary sanity boundary for width specification


static int
_nirt_core_fmt_sp_width_precision_check(struct nirt_core_state *nss, std::string &fmt_sp)
{
    size_t sp = fmt_sp.find_first_of(NIRT_PRINTF_PRECISION);
    size_t ep = fmt_sp.find_last_of(NIRT_PRINTF_PRECISION);
    if (sp == std::string::npos) return 0; // no width/precision settings is acceptable
    std::string p = fmt_sp.substr(sp, ep - sp + 1);
    size_t invalid_char = p.find_first_not_of(NIRT_PRINTF_PRECISION);
    if (invalid_char != std::string::npos) {
	nirt_core_err(nss, "Error: invalid characters in precision substring (\042%s\042) of format specifier \042%s\042\n", p.c_str(), fmt_sp.c_str());
	return -1;
    }

    /* If we've got one or more numbers, check them for sanity */
    size_t ps = p.find_first_of(".");
    std::string wn, pn;
    if (ps != std::string::npos) {
	if (ps == 0) {
	    pn = p.substr(1, std::string::npos);
	} else {
	    pn = p.substr(ps + 1, std::string::npos);
	    wn = p.substr(0, ps);
	}
    } else {
	wn = p;
    }
    if (wn.length() > 0) {
	// Width check
	struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;
	int w = 0;
	const char *wn_cstr = wn.c_str();
	if (!bu_arg_integer_from_str(&optparse_msg, &w, wn_cstr, 10)) {
	    nirt_core_err(nss, "Error reading format specifier width from substring \042%s\042 of specifier \042%s\042: %s\n", wn.c_str(), fmt_sp.c_str(), bu_vls_cstr(&optparse_msg));
	    bu_vls_free(&optparse_msg);
	    return -1;
	}
	bu_vls_free(&optparse_msg);
	if (w > NIRT_PRINTF_MAXWIDTH) {
	    nirt_core_err(nss, "Error: width specification in format specifier substring \042%s\042 of specifier \042%s\042 exceeds allowed max width (%d)\n", wn.c_str(), fmt_sp.c_str(), NIRT_PRINTF_MAXWIDTH);
	    return -1;
	}
    }
    if (pn.length() > 0) {
	// Precision check
	struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;
	int p_num = 0;
	const char *pn_cstr = pn.c_str();
	if (!bu_arg_integer_from_str(&optparse_msg, &p_num, pn_cstr, 10)) {
	    nirt_core_err(nss, "Error reading format specifier precision from substring \042%s\042 of specifier \042%s\042: %s\n", pn.c_str(), fmt_sp.c_str(), bu_vls_cstr(&optparse_msg));
	    bu_vls_free(&optparse_msg);
	    return -1;
	}
	bu_vls_free(&optparse_msg);

	switch (fmt_sp.c_str()[fmt_sp.length()-1]) {
	    case 'd':
	    case 'i':
		if (p_num > std::numeric_limits<int>::digits10) {
		    nirt_core_err(nss, "Error: precision specification in format specifier substring \042%s\042 of specifier \042%s\042 exceeds allowed maximum (%d)\n", pn.c_str(), fmt_sp.c_str(), std::numeric_limits<int>::digits10);
		    return -1;
		}
		break;
	    case 'f':
	    case 'e':
	    case 'E':
	    case 'g':
	    case 'G':
		if (p_num > std::numeric_limits<fastf_t>::max_digits10) {
		    nirt_core_err(nss, "Error: precision specification in format specifier substring \042%s\042 of specifier \042%s\042 exceeds allowed maximum (%d)\n", pn.c_str(), fmt_sp.c_str(), std::numeric_limits<fastf_t>::max_digits10);
		    return -1;
		}
		break;
	    case 's':
		if ((size_t)p_num > pn.max_size()) {
		    nirt_core_err(nss, "Error: precision specification in format specifier substring \042%s\042 of specifier \042%s\042 exceeds allowed maximum (%zu)\n", pn.c_str(), fmt_sp.c_str(), pn.max_size());
		    return -1;
		}
		break;
	    default:
		nirt_core_err(nss, "Error: NIRT internal error in format width/precision validation.\n");
		return -1;
		break;
	}
    }
    return 0;
}


static int
_nirt_core_fmt_sp_validate(struct nirt_core_state *nss, std::string &fmt_sp)
{
    // Sanity check any sub-specifiers
    if (_nirt_core_fmt_sp_flags_check(nss, fmt_sp)) return -1;
    if (_nirt_core_fmt_sp_width_precision_check(nss, fmt_sp)) return -1;
    return 0;
}


/* Processes the first format specifier.  (We use _nirt_core_split_fmt to break up a format string into
 * substrings with one format specifier per string - _nirt_core_fmt_sp_get's job is to extract the actual
 * format specifier from those substrings.) */
static int
_nirt_core_fmt_sp_get(struct nirt_core_state *nss, const char *fmt, std::string &fmt_sp)
{
    int found = 0;
    const char *uos = NULL;
    if (!fmt) return -1;
    /* Find uncommented '%' format specifier */
    for (uos = fmt; *uos != '\0'; ++uos) {
	if (*uos == '%' && (*(uos + 1) == '%')) continue;
	if (*uos == '%' && (*(uos + 1) != '\0')) {
	    found++;
	    break;
	}
    }
    if (!found) {
	nirt_core_err(nss, "Error: could not find format specifier in fmt substring \042%s\042\n", fmt);
	return -1;
    }

    // Find the terminating character of the specifier and build
    // the substring.
    std::string wfmt(uos);
    size_t ep = wfmt.find_first_of(NIRT_PRINTF_SPECIFIERS);
    if (ep == std::string::npos) {
	nirt_core_err(nss, "Error: could not find valid format specifier terminator in fmt substring \042%s\042 - candidates are \042%s\042\n", fmt, NIRT_PRINTF_SPECIFIERS);
	return -1;
    }
    fmt_sp = wfmt.substr(0, ep+1);

    // Check for unsupported fmt features
    size_t invalid_char;
    invalid_char = fmt_sp.find_first_of("*");
    if (invalid_char != std::string::npos) {
	nirt_core_err(nss, "Error: NIRT format specifiers do not support wildcard ('*') characters for width or precision: \042%s\042\n", fmt_sp.c_str());
	fmt_sp.clear();
	return -1;
    }
    invalid_char = fmt_sp.find_first_of("hljztL");
    if (invalid_char != std::string::npos) {
	nirt_core_err(nss, "Error: NIRT format specifiers do not support length sub-specifiers: \042%s\042\n", fmt_sp.c_str());
	fmt_sp.clear();
	return -1;
    }

    return 0;
}


/* Given a key and a format specifier string, use the NIRT type to check that the
 * supplied key is an appropriate input for that specifier. */
static int
_nirt_core_fmt_sp_key_check(struct nirt_core_state *nss, const char *key, std::string &fmt_sp)
{
    int key_ok = 1;
    const char *type = NULL;

    if (!nss || !nss->i->val_types || fmt_sp.length() == 0) {
	nirt_core_err(nss, "Internal NIRT format processing error.\n");
	return -1;
    }

    if (!key || strlen(key) == 0) {
	nirt_core_err(nss, "Format specifier \042%s\042 has no matching NIRT value key\n", fmt_sp.c_str());
	return -1;
    }

    type = bu_avs_get(nss->i->val_types, key);
    if (!type) {
	nirt_core_err(nss, "Key \042%s\042 supplied to format specifier \042%s\042 is not a valid NIRT value key\n", key, fmt_sp.c_str());
	return -1;
    }

    switch (fmt_sp.c_str()[fmt_sp.length()-1]) {
	case 'd':
	case 'i':
	    if (!BU_STR_EQUAL(type, "INT")) key_ok = 0;
	    break;
	case 'f':
	case 'e':
	case 'E':
	case 'g':
	case 'G':
	    if (!BU_STR_EQUAL(type, "FLOAT") && !BU_STR_EQUAL(type, "FNOUNIT")) key_ok = 0;
	    break;
	case 's':
	    if (!BU_STR_EQUAL(type, "STRING")) key_ok = 0;
	    break;
	default:
	    nirt_core_err(nss, "Error: format specifier terminator \042%s\042 is invalid/unsupported: \042%c\042 \n", fmt_sp.c_str(), fmt_sp.c_str()[fmt_sp.length()-1]);
	    return -1;
	    break;
    }

    if (!key_ok) {
	nirt_core_err(nss, "Error: NIRT value key \042%s\042 has type %s, which does not match the type expected by format specifier \042%s\042 \n", key, bu_avs_get(nss->i->val_types, key), fmt_sp.c_str());
	return -1;
    }

    return 0;
}


/* Given a format string, produce an array of substrings each of which contain
 * at most one format specifier */
static int
_nirt_core_split_fmt(const char *ofmt, char ***breakout)
{
    int i = 0;
    int fcnt = 0;
    const char *up = NULL;
    const char *uos = NULL;
    char **fstrs = NULL;
    struct bu_vls specifier = BU_VLS_INIT_ZERO;
    if (!ofmt) return -1;
    char *cfmt = bu_strdup(ofmt);
    char *fmt = cfmt;

    /* Count maximum possible number of format specifiers.  We have at most
     * fcnt+1 "units" to handle */
    fcnt = _nirt_core_fmt_sp_cnt(fmt);
    fstrs = (char **)bu_calloc(fcnt + 1, sizeof(const char *), "output formatters");

    /* initialize to just after the initial '"' char */
    uos = (fmt[0] == '"') ? fmt + 1 : fmt;
    if (fmt[strlen(fmt)-1] == '"') fmt[strlen(fmt)-1] = '\0';

    /* Find one specifier per substring breakout */
    fcnt = 0;
    while (*uos != '\0') {
	int have_specifier= 0;
	up = uos;
	/* Find first '%' format specifier*/
	for (; *uos != '\0'; ++uos) {
	    if (*uos == '%' && (*(uos + 1) == '%')) continue;
	    if (*uos == '%' && have_specifier) break;
	    if (*uos == '%' && !have_specifier) have_specifier = 1;
	}

	/* Store the format. */
	bu_vls_trunc(&specifier, 0);
	while (up != uos) {
	    if (*up == '\\') {
		switch (*(up + 1)) {
		    case 'n':
			bu_vls_putc(&specifier, '\n');
			up += 2;
			break;
		    case '\042':
		    case '\047':
		    case '\134':
			bu_vls_printf(&specifier, "%c", *(up + 1));
			up += 2;
			break;
		    default:
			bu_vls_putc(&specifier, *up++);
			break;
		}
	    } else {
		bu_vls_putc(&specifier, *up++);
	    }
	}
	fstrs[fcnt] = bu_strdup(bu_vls_cstr(&specifier));
	fcnt++;
    }
    if (fcnt) {
	(*breakout) = (char **)bu_calloc(fcnt, sizeof(const char *), "breakout");
	for (i = 0; i < fcnt; i++) {
	    (*breakout)[i] = fstrs[i];
	}
	bu_free(fstrs, "temp container");
	bu_vls_free(&specifier);
	bu_free(cfmt, "fmt cpy");
	return fcnt;
    } else {
	bu_free(fstrs, "temp container");
	bu_vls_free(&specifier);
	bu_free(cfmt, "fmt cpy");
	return -1;
    }
}


/* Given a vector breakout of a format string, generate the NIRT report string
 * displaying the full, assembled format string and listing NIRT keys (Items) */
static void
_nirt_core_print_fmt_str(struct bu_vls *ostr, std::vector<std::pair<std::string,std::string> > &fmt_vect)
{
    std::string fmt_str, fmt_keys;
    std::vector<std::pair<std::string,std::string> >::iterator f_it;

    if (!ostr) return;

    for(f_it = fmt_vect.begin(); f_it != fmt_vect.end(); f_it++) {
	for (std::string::size_type i = 0; i < (*f_it).first.size(); ++i) {
	    if ((*f_it).first[i] == '\n')  {
		fmt_str.push_back('\\');
		fmt_str.push_back('n');
	    } else {
		fmt_str.push_back((*f_it).first[i]);
	    }
	}
	fmt_keys.append(" ");
	fmt_keys.append((*f_it).second);
    }
    bu_vls_sprintf(ostr, "Format: \042%s\042\nItem(s):%s", fmt_str.c_str(), fmt_keys.c_str());
    bu_vls_trimspace(ostr);
}


/* Given a vector breakout of a format string, generate the NIRT fmt command that
 * created it */
static void
_nirt_core_print_fmt_cmd(struct bu_vls *ostr, char f, std::vector<std::pair<std::string,std::string> > &fmt_vect)
{
    std::string fmt_str, fmt_keys;
    std::vector<std::pair<std::string,std::string> >::iterator f_it;

    if (!ostr) return;

    for(f_it = fmt_vect.begin(); f_it != fmt_vect.end(); f_it++) {
	for (std::string::size_type i = 0; i < (*f_it).first.size(); ++i) {
	    if ((*f_it).first[i] == '\n')  {
		fmt_str.push_back('\\');
		fmt_str.push_back('n');
	    } else {
		fmt_str.push_back((*f_it).first[i]);
	    }
	}
	fmt_keys.append(" ");
	fmt_keys.append((*f_it).second);
    }
    bu_vls_sprintf(ostr, "fmt %c \042%s\042%s\n", f, fmt_str.c_str(), fmt_keys.c_str());
}


/* Translate NIRT fmt substrings into fully evaluated printf output, while also
 * handling units on key values.  This should never be called using any fmt
 * string that hasn't been validated by _nirt_core_fmt_sp_validate and _nirt_core_fmt_sp_key_check */
#define nirt_print_key(keystr,val) \
    do {if (BU_STR_EQUAL(key, keystr)) { bu_vls_printf(ostr, fmt, val); return; } } \
    while (0)


void
_nirt_core_print_fmt_substr(struct nirt_core_state *nss, struct bu_vls *ostr, const char *fmt, const char *key, struct nirt_core_output_record *r, fastf_t base2local)
{
    if (!ostr || !fmt || !r) return;
    if (!key || !strlen(key)) {
	bu_vls_printf(ostr, "%s", fmt);
	return;
    }

    /* nirt_cmd is a special key to allow a nirt output to reproduce a command that would recreate
     * the execution. */
    if (BU_STR_EQUAL(key, "nirt_cmd")) {
	struct bu_vls c_nirtcmd = BU_VLS_INIT_ZERO;
	if (nirt_core_cmd_str(&c_nirtcmd, nss)) {
	    bu_vls_printf(ostr, fmt, bu_vls_cstr(&c_nirtcmd));
	} else {
	    bu_vls_printf(ostr, fmt, bu_vls_cstr(&nss->nirt_cmd));
	}
	bu_vls_free(&c_nirtcmd);
	return;
    }

    nirt_print_key("x_orig", r->orig[X] * base2local);
    nirt_print_key("y_orig", r->orig[Y] * base2local);
    nirt_print_key("z_orig", r->orig[Z] * base2local);
    nirt_print_key("h", r->h * base2local);
    nirt_print_key("v", r->v * base2local);
    nirt_print_key("d_orig", r->d_orig * base2local);
    nirt_print_key("x_dir", r->dir[X]);
    nirt_print_key("y_dir", r->dir[Y]);
    nirt_print_key("z_dir", r->dir[Z]);
    nirt_print_key("a", r->a);
    nirt_print_key("e", r->e);

    if (!r->seg || r->seg->type == 0) return;

    if (r->seg->type == NIRT_PARTITION_SEG || r->seg->type == NIRT_ALL_SEG) {
	nirt_print_key("x_in", r->seg->in[X] * base2local);
	nirt_print_key("y_in", r->seg->in[Y] * base2local);
	nirt_print_key("z_in", r->seg->in[Z] * base2local);
	nirt_print_key("d_in", r->seg->d_in * base2local);
	nirt_print_key("x_out", r->seg->out[X] * base2local);
	nirt_print_key("y_out", r->seg->out[Y] * base2local);
	nirt_print_key("z_out", r->seg->out[Z] * base2local);
	nirt_print_key("d_out", r->seg->d_out * base2local);
	nirt_print_key("los", r->seg->los * base2local);
	nirt_print_key("scaled_los", r->seg->scaled_los * base2local);
	nirt_print_key("path_name", r->seg->path_name.c_str());
	nirt_print_key("reg_name", r->seg->reg_name.c_str());
	nirt_print_key("reg_id", r->seg->reg_id);
	nirt_print_key("obliq_in", r->seg->obliq_in);
	nirt_print_key("obliq_out", r->seg->obliq_out);
	nirt_print_key("nm_x_in", r->seg->nm_in[X]);
	nirt_print_key("nm_y_in", r->seg->nm_in[Y]);
	nirt_print_key("nm_z_in", r->seg->nm_in[Z]);
	nirt_print_key("nm_d_in", r->seg->nm_d_in);
	nirt_print_key("nm_h_in", r->seg->nm_h_in);
	nirt_print_key("nm_v_in", r->seg->nm_v_in);
	nirt_print_key("nm_x_out", r->seg->nm_out[X]);
	nirt_print_key("nm_y_out", r->seg->nm_out[Y]);
	nirt_print_key("nm_z_out", r->seg->nm_out[Z]);
	nirt_print_key("nm_d_out", r->seg->nm_d_out);
	nirt_print_key("nm_h_out", r->seg->nm_h_out);
	nirt_print_key("nm_v_out", r->seg->nm_v_out);
	nirt_print_key("surf_num_in", r->seg->surf_num_in);
	nirt_print_key("surf_num_out", r->seg->surf_num_out);
	nirt_print_key("claimant_count", r->seg->claimant_count);
	nirt_print_key("claimant_list", r->seg->claimant_list.c_str());
	nirt_print_key("claimant_listn", r->seg->claimant_listn.c_str());
	nirt_print_key("attributes", r->seg->attributes.c_str());
    }

    if (r->seg->type == NIRT_OVERLAP_SEG || r->seg->type == NIRT_ALL_SEG) {
	nirt_print_key("ov_reg1_name", r->seg->ov_reg1_name.c_str());
	nirt_print_key("ov_reg1_id", r->seg->ov_reg1_id);
	nirt_print_key("ov_reg2_name", r->seg->ov_reg2_name.c_str());
	nirt_print_key("ov_reg2_id", r->seg->ov_reg2_id);
	nirt_print_key("ov_sol_in", r->seg->ov_sol_in.c_str());
	nirt_print_key("ov_sol_out", r->seg->ov_sol_out.c_str());
	nirt_print_key("ov_los", r->seg->ov_los * base2local);
	nirt_print_key("ov_x_in", r->seg->ov_in[X] * base2local);
	nirt_print_key("ov_y_in", r->seg->ov_in[Y] * base2local);
	nirt_print_key("ov_z_in", r->seg->ov_in[Z] * base2local);
	nirt_print_key("ov_d_in", r->seg->ov_d_in * base2local);
	nirt_print_key("ov_x_out", r->seg->ov_out[X] * base2local);
	nirt_print_key("ov_y_out", r->seg->ov_out[Y] * base2local);
	nirt_print_key("ov_z_out", r->seg->ov_out[Z] * base2local);
	nirt_print_key("ov_d_out", r->seg->ov_d_out * base2local);
    }

    if (r->seg->type == NIRT_GAP_SEG || r->seg->type == NIRT_ALL_SEG) {
	nirt_print_key("x_in", r->seg->in[X] * base2local);
	nirt_print_key("y_in", r->seg->in[Y] * base2local);
	nirt_print_key("z_in", r->seg->in[Z] * base2local);

	nirt_print_key("x_gap_in", r->seg->gap_in[X] * base2local);
	nirt_print_key("y_gap_in", r->seg->gap_in[Y] * base2local);
	nirt_print_key("z_gap_in", r->seg->gap_in[Z] * base2local);
	nirt_print_key("gap_los", r->seg->gap_los * base2local);
    }

    /* TODO - the fmt command should ideally do checking on format definition
     * to preclude the possibility of needing these error checks... */
    switch (r->seg->type) {
	case NIRT_MISS_SEG:
	    nirt_core_err(nss, "Key %s is not supported in MISS reporting\n", key);
	    break;
	case NIRT_PARTITION_SEG:
	    nirt_core_err(nss, "Key %s is not supported in PARTITION reporting\n", key);
	    break;
	case NIRT_OVERLAP_SEG:
	    nirt_core_err(nss, "Key %s is not supported in OVERLAP reporting\n", key);
	    break;
	case NIRT_GAP_SEG:
	    nirt_core_err(nss, "Key %s is not supported in GAP reporting\n", key);
	    break;
    }
}


/* Generate the full report string defined by the array of fmt,key pairs
 * associated with the supplied type, based on current values */
static void
_nirt_core_report(struct nirt_core_state *nss, char type, struct nirt_core_output_record *r)
{
    struct bu_vls rstr = BU_VLS_INIT_ZERO;
    std::vector<std::pair<std::string,std::string> > *fmt_vect = NULL;
    std::vector<std::pair<std::string,std::string> >::iterator f_it;

    switch (type) {
	case 'r':
	    fmt_vect = &nss->i->fmt.ray;
	    break;
	case 'h':
	    fmt_vect = &nss->i->fmt.head;
	    break;
	case 'p':
	    fmt_vect = &nss->i->fmt.part;
	    break;
	case 'f':
	    fmt_vect = &nss->i->fmt.foot;
	    break;
	case 'm':
	    fmt_vect = &nss->i->fmt.miss;
	    break;
	case 'o':
	    fmt_vect = &nss->i->fmt.ovlp;
	    break;
	case 'g':
	    fmt_vect = &nss->i->fmt.gap;
	    break;
	default:
	    nirt_core_err(nss, "Error: NIRT internal error, attempt to report using unknown fmt type %c\n", type);
	    return;
    }
    for(f_it = fmt_vect->begin(); f_it != fmt_vect->end(); f_it++) {
	const char *key = (*f_it).second.c_str();
	const char *fmt = (*f_it).first.c_str();
	_nirt_core_print_fmt_substr(nss, &rstr, fmt, key, r, nss->i->base2local);
    }
    nirt_core_out(nss, "%s", bu_vls_cstr(&rstr));
    bu_vls_free(&rstr);
}


/************************
 * Raytracing Callbacks *
 ************************/

static void
_nirt_core_find_ovlps(std::set<struct nirt_core_overlap *> &ovlps, struct nirt_core_state *nss, struct partition *pp)
{
    struct nirt_core_overlap *op;

    for (op = nss->i->vals->ovlp_list.forw; op != &(nss->i->vals->ovlp_list); op = op->forw) {
	if (((pp->pt_inhit->hit_dist <= op->in_dist)
		    && (op->in_dist <= pp->pt_outhit->hit_dist)) ||
		((pp->pt_inhit->hit_dist <= op->out_dist)
		 && (op->in_dist <= pp->pt_outhit->hit_dist))) {
	    ovlps.insert(op);
	}
    }
}


static bool
_nirt_core_in_ovlp(struct nirt_core_overlap **op, std::set<struct nirt_core_overlap *> &ovlps, fastf_t curr_dist)
{
    fastf_t closest_dist = MAX_FASTF;
    struct nirt_core_overlap *closest_ovlp = NULL;
    fastf_t furthest_containing_dist = -MAX_FASTF;
    struct nirt_core_overlap *containing_ovlp = NULL;
    std::set<struct nirt_core_overlap *> to_erase;
    std::set<struct nirt_core_overlap *>::iterator o_it;
    for (o_it = ovlps.begin(); o_it != ovlps.end(); o_it++) {
	struct nirt_core_overlap *o = *o_it;
	// If the overlap is behind the current distance, skip
	if (o->in_dist < curr_dist && o->out_dist < curr_dist)
	    continue;
	// If the overlap contains the current distance, record it
	if ((o->in_dist < curr_dist || NEAR_EQUAL(o->in_dist, curr_dist, VUNITIZE_TOL)) &&
		(o->out_dist > curr_dist || NEAR_EQUAL(o->out_dist, curr_dist, VUNITIZE_TOL))) {
	    if (furthest_containing_dist < o->out_dist) {
		furthest_containing_dist = o->out_dist;
		if (containing_ovlp) {
		    // Found another overlap with a further distance - we don't
		    // want this one
		    to_erase.insert(containing_ovlp);
		}
		containing_ovlp = o;
	    } else {
		// Contains the point, but there's another overlap with
		// a further distance - we don't want this one
		to_erase.insert(o);
	    }
	}
	// If the overlap is beyond the current distance, see if it is
	// the closest
	if (o->in_dist > curr_dist) {
	    if (closest_dist > o->in_dist) {
		closest_dist = o->in_dist;
		closest_ovlp = o;
	    }
	}
    }

    // If multiple overlaps contain the current distance, we need to erase
    // all but the longest from the set so we don't further complicate
    // plotting.
    for (o_it = to_erase.begin(); o_it != to_erase.end(); ++o_it) {
	ovlps.erase(*o_it);
    }

    if (containing_ovlp) {
	*op = containing_ovlp;
    } else {
	*op = closest_ovlp;
    }

    return (containing_ovlp) ? true : false;
}


static struct nirt_core_overlap *
_nirt_core_find_ovlp(struct nirt_core_state *nss, struct partition *pp)
{
    struct nirt_core_overlap *op;

    for (op = nss->i->vals->ovlp_list.forw; op != &(nss->i->vals->ovlp_list); op = op->forw) {
	if (((pp->pt_inhit->hit_dist <= op->in_dist)
		    && (op->in_dist <= pp->pt_outhit->hit_dist)) ||
		((pp->pt_inhit->hit_dist <= op->out_dist)
		 && (op->in_dist <= pp->pt_outhit->hit_dist)))
	    break;
    }
    return (op == &(nss->i->vals->ovlp_list)) ? NIRT_OVERLAP_NULL : op;
}


static void
_nirt_core_del_ovlp(struct nirt_core_overlap *op)
{
    op->forw->backw = op->backw;
    op->backw->forw = op->forw;
    bu_free((char *)op, "free op in del_ovlp");
}


void
_nirt_core_init_ovlp(struct nirt_core_state *nss)
{
    nss->i->vals->ovlp_list.forw = nss->i->vals->ovlp_list.backw = &(nss->i->vals->ovlp_list);
}


extern "C" int
_nirt_core_if_hit(struct application *ap, struct partition *part_head, struct seg *UNUSED(finished_segs))
{
    struct bu_list *vhead;
    struct nirt_core_state *nss = (struct nirt_core_state *)ap->a_uptr;
    struct nirt_core_output_record *vals = nss->i->vals;
    int part_nm = 0;
    struct nirt_core_overlap *ovp;
    struct partition *part;
    int ev_odd = 1; /* first partition is colored as "odd" */
    point_t out_old = VINIT_ZERO;
    double d_out_old = 0.0;
    nirt_core_seg *s = new nirt_core_seg;
    if (vals->seg) {
	delete vals->seg;
	vals->seg = NULL;
    }
    vals->seg = s;

    _nirt_core_report(nss, 'r', vals);
    _nirt_core_report(nss, 'h', vals);

    if (nss->i->overlap_claims == NIRT_CLI_OVLP_REBUILD_FASTGEN) {
	rt_rebuild_overlaps(part_head, ap, 1);
    } else if (nss->i->overlap_claims == NIRT_CLI_OVLP_REBUILD_ALL) {
	rt_rebuild_overlaps(part_head, ap, 0);
    }

    for (part = part_head->pt_forw; part != part_head; part = part->pt_forw) {
	s->type = NIRT_PARTITION_SEG;

	++part_nm;

	/* Update the output values */
	RT_HIT_NORMAL(s->nm_in, part->pt_inhit, part->pt_inseg->seg_stp,
		&ap->a_ray, part->pt_inflip);
	RT_HIT_NORMAL(s->nm_out, part->pt_outhit, part->pt_outseg->seg_stp,
		&ap->a_ray, part->pt_outflip);
	VMOVE(s->in, part->pt_inhit->hit_point);
	VMOVE(s->out, part->pt_outhit->hit_point);
	if (part_nm > 1) VMOVE(s->gap_in, out_old);

	nirt_core_debug_log(nss, NIRT_DEBUG_HITS, "Partition %d entry: (%g, %g, %g) exit: (%g, %g, %g)\n",
		part_nm, V3ARGS(s->in), V3ARGS(s->out));

	s->d_in = d_calc(nss, s->in);
	s->d_out = d_calc(nss, s->out);
	s->nm_d_in = d_calc(nss, s->nm_in);
	s->nm_h_in = h_calc(nss, s->nm_in);
	s->nm_v_in = v_calc(nss, s->nm_in);

	s->nm_d_out = d_calc(nss, s->nm_out);
	s->nm_h_out = h_calc(nss, s->nm_out);
	s->nm_v_out = v_calc(nss, s->nm_out);

	s->los = s->d_in - s->d_out;
	s->scaled_los = 0.01 * s->los * part->pt_regionp->reg_los;

	if (part_nm > 1) {
	    /* old d_out - new d_in */
	    s->gap_los = d_out_old - s->d_in;

	    if (s->gap_los > 0) {
		s->type = NIRT_GAP_SEG;
		_nirt_core_report(nss, 'g', vals);
		{
		    nirt_core_seg gseg;
		    gseg.type = NIRT_GAP_SEG;
		    VMOVE(gseg.in, out_old);
		    VMOVE(gseg.out, s->in);
		    gseg.gap_los = s->gap_los;
		    _nirt_core_diff_add_seg(nss, &gseg);
		}
		/* vlist segment for gap */
		{
		    int rgb[3] = {0, 0, 0};
		    bu_color_to_rgb_ints(&nss->color_gap, &rgb[RED], &rgb[GRN], &rgb[BLU]);
		    vhead = bv_vlblock_find(nss->i->segs, rgb[RED], rgb[GRN], rgb[BLU]);
		    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, s->gap_in, BV_VLIST_LINE_MOVE);
		    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, s->in, BV_VLIST_LINE_DRAW);
		}
		nss->i->b_segs = true;
		s->type = NIRT_PARTITION_SEG;
	    }
	}
	VMOVE(out_old, s->out); // Stash the out value for gap_los calculation in the next partition
	d_out_old = s->d_out; // Stash the d_out value for gap_los calculation in the next partition

	s->path_name = std::string(part->pt_regionp->reg_name);
	{
	    char *tmp_regname = (char *)bu_calloc(s->path_name.size() + 1, sizeof(char), "tmp reg_name");
	    bu_path_basename(part->pt_regionp->reg_name, tmp_regname);
	    s->reg_name = std::string(tmp_regname);
	    bu_free(tmp_regname, "tmp reg_name");
	}

	s->reg_id = part->pt_regionp->reg_regionid;
	s->surf_num_in = part->pt_inhit->hit_surfno;
	s->surf_num_out = part->pt_outhit->hit_surfno;
	s->obliq_in = _nirt_core_get_obliq(ap->a_ray.r_dir, s->nm_in);
	s->obliq_out = _nirt_core_get_obliq(ap->a_ray.r_dir, s->nm_out);

	s->claimant_list = std::string();
	s->claimant_listn = std::string();
	if (part->pt_overlap_reg == 0) {
	    s->claimant_count = 1;
	} else {
	    struct region **rpp;
	    struct bu_vls tmpcp = BU_VLS_INIT_ZERO;
	    s->claimant_count = 0;
	    for (rpp = part->pt_overlap_reg; *rpp != REGION_NULL; ++rpp) {
		char *base = NULL;
		if (s->claimant_count) {
		    s->claimant_list.push_back(' ');
		}
		s->claimant_count++;
		bu_vls_sprintf(&tmpcp, "%s", (*rpp)->reg_name);
		base = bu_path_basename(bu_vls_cstr(&tmpcp), NULL);
		s->claimant_list.append(base);
		bu_free(base, "bu_path_basename");
	    }
	    bu_vls_free(&tmpcp);

	    /* insert newlines instead of spaces for listn */
	    s->claimant_listn = s->claimant_list;
	    s->claimant_listn.replace(s->claimant_listn.begin(), s->claimant_listn.end(), ' ', '\n');
	}

	s->attributes = std::string();
	std::set<std::string>::iterator a_it;
	for (a_it = nss->i->attrs.begin(); a_it != nss->i->attrs.end(); a_it++) {
	    const char *key = (*a_it).c_str();
	    const char *val = bu_avs_get(&part->pt_regionp->attr_values, key);
	    if (val != NULL) {
		s->attributes.append(" ");
		s->attributes.append(key);
		s->attributes.append("=");
		s->attributes.append(val);
	    }
	}

	_nirt_core_report(nss, 'p', vals);

	/* vlist segment for hit */
	int seg_rgb[3] = {0, 0, 0};
	if (ev_odd % 2) {
	    bu_color_to_rgb_ints(&nss->color_odd, &seg_rgb[RED], &seg_rgb[GRN], &seg_rgb[BLU]);
	} else {
	    bu_color_to_rgb_ints(&nss->color_even, &seg_rgb[RED], &seg_rgb[GRN], &seg_rgb[BLU]);
	}
	int ovlp_rgb[3] = {0, 0, 0};
	bu_color_to_rgb_ints(&nss->color_ovlp, &ovlp_rgb[RED], &ovlp_rgb[GRN], &ovlp_rgb[BLU]);

	/* Plotting gets a little tricky if there are overlaps involved - to ensure
	 * proper drawing, we want to only draw the portions of the segment that
	 * aren't part of an overlap as the segment rgb and draw the overlap parts
	 * as the ovlp rgb. It is possible to have an overlap be a subset of a
	 * segment, in which case we need to finish drawing the segment after we
	 * have drawn the overlap.  We thus find all overlaps that overlay this
	 * segment.  If we have them, we march down them until either we plot an
	 * overlap that corresponds to the end of the segment or we draw the final
	 * part of the segment. At least at the moment overlap seg reporting is
	 * destructive, so do the plotting up front. */
	std::set<struct nirt_core_overlap *> seg_ovlps;
	_nirt_core_find_ovlps(seg_ovlps, nss, part);
	if (!seg_ovlps.size()) {
	    // Easy case - no ovlps, just draw the segment
	    vhead = bv_vlblock_find(nss->i->segs, seg_rgb[RED], seg_rgb[GRN], seg_rgb[BLU]);
	    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, s->in, BV_VLIST_LINE_MOVE);
	    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, s->out, BV_VLIST_LINE_DRAW);
	} else {
	    // Have ovlps - need to be nuanced about what we draw and when
	    fastf_t curr_dist = part->pt_inhit->hit_dist;
	    point_t curr_pnt;
	    VMOVE(curr_pnt, s->in);
	    while (seg_ovlps.size()) {
		struct nirt_core_overlap *op = NULL;
		if (_nirt_core_in_ovlp(&op, seg_ovlps, curr_dist)) {
		    point_t overlap_start;
		    if (NEAR_EQUAL(op->in_dist, part->pt_outhit->hit_dist, ap->a_rt_i->rti_tol.dist)) {
			VMOVE(overlap_start, op->in_point);
			VMOVE(curr_pnt, op->out_point);
			curr_dist = op->out_dist;
		    } else {
			VMOVE(overlap_start, curr_pnt);
			curr_dist = (op->out_dist < part->pt_outhit->hit_dist) ? op->out_dist : part->pt_outhit->hit_dist;
			VJOIN1(curr_pnt, ap->a_ray.r_pt, curr_dist, ap->a_ray.r_dir);
		    }
		    vhead = bv_vlblock_find(nss->i->segs, ovlp_rgb[RED], ovlp_rgb[GRN], ovlp_rgb[BLU]);
		    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, overlap_start, BV_VLIST_LINE_MOVE);
		    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, curr_pnt, BV_VLIST_LINE_DRAW);
		    seg_ovlps.erase(op);
		} else {
		    // Current distance is not in an overlap.  If op ended up as non-NULL,
		    // there is still an overlap ahead of the curr_dist in the segment.
		    // If that is the case, we need to draw segment color from the current distance
		    // to the start of the next overlap.  Otherwise, we need to complete the
		    // segment.
		    vhead = bv_vlblock_find(nss->i->segs, seg_rgb[RED], seg_rgb[GRN], seg_rgb[BLU]);
		    BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, curr_pnt, BV_VLIST_LINE_MOVE);
		    if (op) {
			BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, op->in_point, BV_VLIST_LINE_DRAW);
			VMOVE(curr_pnt, op->in_point);
			curr_dist = op->in_dist;
		    } else {
			BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, s->out, BV_VLIST_LINE_DRAW);
		    }
		}
	    }
	    if (curr_dist < part->pt_outhit->hit_dist) {
		vhead = bv_vlblock_find(nss->i->segs, seg_rgb[RED], seg_rgb[GRN], seg_rgb[BLU]);
		BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, curr_pnt, BV_VLIST_LINE_MOVE);
		BV_ADD_VLIST(nss->i->segs->free_vlist_hd, vhead, s->out, BV_VLIST_LINE_DRAW);
	    }
	}
	nss->i->b_segs = true;

	// Bump even/odd counter
	ev_odd++;

	/* done with hit portion - if diff, stash */
	_nirt_core_diff_add_seg(nss, s);


	// Report on (and delete) overlaps
	while ((ovp = _nirt_core_find_ovlp(nss, part)) != NIRT_OVERLAP_NULL) {

	    s->type = NIRT_OVERLAP_SEG;

	    // TODO - do this more cleanly
	    char *copy_ovlp_reg1 = bu_strdup(ovp->reg1->reg_name);
	    char *copy_ovlp_reg2 = bu_strdup(ovp->reg2->reg_name);
	    char *t1 = (char *)bu_calloc(strlen(copy_ovlp_reg1), sizeof(char), "if_hit sval2");
	    bu_path_basename(copy_ovlp_reg1, t1);
	    s->ov_reg1_name = std::string(t1);
	    bu_free(t1, "t1");
	    bu_free(copy_ovlp_reg1, "cp1");
	    char *t2 = (char *)bu_calloc(strlen(copy_ovlp_reg2), sizeof(char), "if_hit sval3");
	    bu_path_basename(copy_ovlp_reg2, t2);
	    s->ov_reg2_name = std::string(t2);
	    bu_free(t2, "t2");
	    bu_free(copy_ovlp_reg2, "cp2");


	    s->ov_reg1_id = ovp->reg1->reg_regionid;
	    s->ov_reg2_id = ovp->reg2->reg_regionid;
	    s->ov_sol_in = std::string(part->pt_inseg->seg_stp->st_dp->d_namep);
	    s->ov_sol_out = std::string(part->pt_outseg->seg_stp->st_dp->d_namep);
	    VMOVE(s->ov_in, ovp->in_point);
	    VMOVE(s->ov_out, ovp->out_point);

	    s->ov_d_in = vals->d_orig - ovp->in_dist; // TODO looks sketchy in NIRT - did they really mean target(D) ?? -> (VTI_XORIG + 3 -> VTI_H)
	    s->ov_d_out = vals->d_orig - ovp->out_dist; // TODO looks sketchy in NIRT - did they really mean target(D) ?? -> (VTI_XORIG + 3 -> VTI_H)
	    s->ov_los = s->ov_d_in - s->ov_d_out;

	    _nirt_core_report(nss, 'o', vals);

	    /* Diff */
	    {
		nirt_core_seg novlp = *s;
		VMOVE(novlp.in, s->ov_in);
		VMOVE(novlp.out, s->ov_out);
		_nirt_core_diff_add_seg(nss, &novlp);
	    }

	    _nirt_core_del_ovlp(ovp);
	}

    }

    _nirt_core_report(nss, 'f', vals);

    if (vals->ovlp_list.forw != &(vals->ovlp_list)) {
	nirt_core_err(nss, "Previously unreported overlaps.  Shouldn't happen\n");
	ovp = vals->ovlp_list.forw;
	while (ovp != &(vals->ovlp_list)) {
	    nirt_core_err(nss, " OVERLAP:\n\t%s %s (%g %g %g) %g\n", ovp->reg1->reg_name, ovp->reg2->reg_name, V3ARGS(ovp->in_point), ovp->out_dist - ovp->in_dist);
	    ovp = ovp->forw;
	}
    }

    /* We're done reporting - let print get at everything */
    vals->seg->type = NIRT_ALL_SEG;

    return HIT;
}


extern "C" int
_nirt_core_if_miss(struct application *ap)
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ap->a_uptr;
    _nirt_core_report(nss, 'r', nss->i->vals);
    _nirt_core_report(nss, 'm', nss->i->vals);

    // TODO - handle miss diffing...

    return MISS;
}


extern "C" int
_nirt_core_if_overlap(struct application *ap, struct partition *pp, struct region *reg1, struct region *reg2, struct partition *InputHdp)
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ap->a_uptr;
    struct nirt_core_overlap *o;
    BU_ALLOC(o, struct nirt_core_overlap);
    o->ap = ap;
    o->pp = pp;
    o->reg1 = reg1;
    o->reg2 = reg2;
    o->in_dist = pp->pt_inhit->hit_dist;
    o->out_dist = pp->pt_outhit->hit_dist;
    VJOIN1(o->in_point, ap->a_ray.r_pt, pp->pt_inhit->hit_dist, ap->a_ray.r_dir);
    VJOIN1(o->out_point, ap->a_ray.r_pt, pp->pt_outhit->hit_dist, ap->a_ray.r_dir);

    /* Insert the new overlap into the list of overlaps */
    o->forw = nss->i->vals->ovlp_list.forw;
    o->backw = &(nss->i->vals->ovlp_list);
    o->forw->backw = o;
    nss->i->vals->ovlp_list.forw = o;

    /* Match current BRL-CAD default behavior */
    return rt_defoverlap (ap, pp, reg1, reg2, InputHdp);
}

/**************
 *  Commands  *
 **************/

struct nirt_cmd_desc {
    const char *cmd;  // Must match the eventual bu_cmtab key
    const char *desc;
    const char *args;
};

static const struct nirt_cmd_desc nirt_descs[] = {
    { "attr",           "select attributes",                             NULL },
    { "ae",             "set/query azimuth and elevation",               "azimuth elevation" },
    { "center",         "set/query target coordinates",                  "X Y Z" },
    { "color",          "set/query plot colors",                         "<odd|even|gap|ovlp> [r/g/b]" },
    { "dir",            "set/query direction vector",                    "x-component y-component z-component" },
    { "diff",           "compare and replay rtcmp shot records",          "<subcommand> [args]" },
    { "hv",             "set/query gridplane coordinates",               "horz vert [dist]" },
    { "xyz",            "set/query target coordinates",                  "X Y Z" },
    { "s",              "shoot a ray at the target",                     NULL },
    { "backout",        "back out of model",                             NULL },
    { "useair",         "set/query use of air",                          "<0|1|2|...>" },
    { "units",          "set/query local units",                         "<mm|cm|m|in|ft>" },
    { "overlap_claims", "set/query overlap rebuilding/retention",        "<0|1|2|3>" },
    { "fmt",            "set/query output formats",                      "{rhpfmog} format item item ..." },
    { "plotfile",       "designate an output file to hold plot data",    "file" },
    { "print",          "query an output item",                          "item" },
    { "debug",          "set/query nirt debug flags",                    "[-h] [-l [lib]] [-C [lib]] [-V [lib] [val]] [lib [flag]]" },
    { "q",              "quit",                                          NULL },
    { "?",              "display this help menu",                        NULL },
    { (char *)NULL,     NULL,                                            NULL}
};


static const char *
_nirt_core_get_desc_args(const char *key)
{
    const struct nirt_cmd_desc *d;
    for (d = nirt_descs; d->cmd; d++) {
	if (BU_STR_EQUAL(d->cmd, key)) return d->args;
    }
    return NULL;
}


extern "C" int
_nirt_core_cmd_attr(void *ns, int argc, const char *argv[])
{
    if (!ns) return -1;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    struct nirt_attr_args {
	int print_help;
	int print;
	int flush;
	int validate;
    } args = {0, 0, 0, 0};
    static const struct bu_arg_option options[] = {
	BU_ARG_FLAG("h", "help", struct nirt_attr_args, print_help,
	    "Print help and exit"),
	BU_ARG_FLAG("p", "print", struct nirt_attr_args, print,
	    "Print active attributes"),
	BU_ARG_FLAG("f", "flush", struct nirt_attr_args, flush,
	    "Clear the attribute list"),
	BU_ARG_FLAG("v", NULL, struct nirt_attr_args, validate,
	    "Accept only attributes used by active database objects"),
	BU_ARG_OPTION_NULL
    };
    static const struct bu_arg_operand operands[] = {
	BU_ARG_OPERAND("attributes", BU_ARG_VALUE_STRING, 0,
	    BU_ARG_COUNT_UNLIMITED, "Attributes to activate", NULL),
	BU_ARG_OPERAND_NULL
    };
    static const struct bu_arg_schema schema = BU_ARG_SCHEMA(
	"attr", "Manage reported attributes", options, operands,
	BU_ARG_PARSE_INTERSPERSED,
	BU_ARG_SCHEMA_META_HELP(NULL, NULL, NULL, NULL, NULL));
    int i = 0;
    int ac = 0;
    size_t orig_size = nss->i->attrs.size();
    struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;

    argv++; argc--;

    int operand_index = bu_arg_schema_parse(&schema, &args, &optparse_msg,
	argc, (const char **)argv);
    if (operand_index < 0) {
	char *help = bu_arg_schema_help(&schema, "attr");
	nirt_core_err(nss, "Error parsing attr arguments: %s\n\n%s\n",
		bu_vls_cstr(&optparse_msg), help ? help : "");
	if (help) bu_free(help, "help str");
	bu_vls_free(&optparse_msg);
	return -1;
    }
    bu_vls_free(&optparse_msg);
    ac = argc - operand_index;
    argv += operand_index;

    if (args.flush) nss->i->attrs.clear();

    if (args.print_help || (args.print && ac > 0)) {
	char *help = bu_arg_schema_help(&schema, "attr");
	nirt_core_err(nss, "%s", help ? help : "");
	if (help) bu_free(help, "help str");
	return -1;
    }
    if (args.print || ac == 0) {
	std::set<std::string>::iterator a_it;
	for (a_it = nss->i->attrs.begin(); a_it != nss->i->attrs.end(); a_it++) {
	    nirt_core_out(nss, "\042%s\042\n", (*a_it).c_str());
	}
	return 0;
    }

    for (i = 0; i < ac; i++) {
	const char *sattr = db5_standard_attribute(db5_standardize_attribute(argv[i]));
	if (args.validate) {
	    //TODO - check against the .g for any usage of the attribute
	}
	/* If there is a standardized version of this attribute that is
	 * different from the supplied version, activate it as well. */
	if (sattr) {
	    nss->i->attrs.insert(sattr);
	} else {
	    nss->i->attrs.insert(argv[i]);
	}
    }

    if (nss->i->attrs.size() != orig_size) {
	nss->i->need_reprep = 1;
    }
    return 0;
}


extern "C" int
_nirt_core_cmd_az_el(void *ns, int argc, const char *argv[])
{
    fastf_t az = 0.0;
    fastf_t el = 0.0;
    int ret = 0;
    struct bu_vls opt_msg = BU_VLS_INIT_ZERO;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	nirt_core_out(nss, "(az, el) = (%4.2f, %4.2f)\n", nss->i->vals->a, nss->i->vals->e);
	return 0;
    }

    argv++; argc--;

    if (argc != 2) {
	nirt_core_err(nss, "Usage:  ae %s\n", _nirt_core_get_desc_args("ae"));
	return -1;
    }

    if (!bu_arg_number_from_str(&opt_msg, &az, argv[0])) {
	nirt_core_err(nss, "Error reading azimuth: %s\n", bu_vls_cstr(&opt_msg));
	ret = -1;
	goto azel_done;
    }

    if (fabs(az) > 360) {
	nirt_core_err(nss, "Error:  |azimuth| <= 360\n");
	ret = -1;
	goto azel_done;
    }

    argc--; argv++;
    if (!bu_arg_number_from_str(&opt_msg, &el, argv[0])) {
	nirt_core_err(nss, "%s\n", bu_vls_cstr(&opt_msg));
	ret = -1;
	goto azel_done;
    }

    if (fabs(el) > 90) {
	nirt_core_err(nss, "Error:  |elevation| <= 90\n");
	ret = -1;
	goto azel_done;
    }

    nss->i->vals->a = az;
    nss->i->vals->e = el;
    _nirt_core_ae2dir(nss);
    ret = 0;

azel_done:
    bu_vls_free(&opt_msg);
    return ret;
}


extern "C" int
_nirt_core_cmd_dir_vect(void *ns, int argc, const char *argv[])
{
    vect_t dir = VINIT_ZERO;
    struct bu_vls opt_msg = BU_VLS_INIT_ZERO;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	nirt_core_out(nss, "(x, y, z) = (%4.2f, %4.2f, %4.2f)\n", V3ARGS(nss->i->vals->dir));
	return 0;
    }

    argc--; argv++;
    if (argc != 3) {
	nirt_core_err(nss, "Usage:  dir %s\n", _nirt_core_get_desc_args("dir"));
	return -1;
    }

    if (bu_arg_vector3_from_argv(dir, 3, argv) != 3) {
	nirt_core_err(nss, "%s\n", bu_vls_cstr(&opt_msg));
	bu_vls_free(&opt_msg);
	return -1;
    }

    VUNITIZE(dir);
    VMOVE(nss->i->vals->dir, dir);
    _nirt_core_dir2ae(nss);
    return 0;
}


extern "C" int
_nirt_core_cmd_grid_coor(void *ns, int argc, const char *argv[])
{
    vect_t grid = VINIT_ZERO;
    struct bu_vls opt_msg = BU_VLS_INIT_ZERO;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	VSET(grid, nss->i->vals->h, nss->i->vals->v, nss->i->vals->d_orig);
	VSCALE(grid, grid, nss->i->base2local);
	nirt_core_out(nss, "(h, v, d) = (%4.2f, %4.2f, %4.2f)\n", V3ARGS(grid));
	return 0;
    }

    argc--; argv++;
    if (argc != 2 && argc != 3) {
	nirt_core_err(nss, "Usage:  hv %s\n", _nirt_core_get_desc_args("hv"));
	return -1;
    }
    if (!bu_arg_number_from_str(&opt_msg, &grid[0], argv[0])) {
	nirt_core_err(nss, "%s\n", bu_vls_cstr(&opt_msg));
	bu_vls_free(&opt_msg);
	return -1;
    }
    argc--; argv++;
    if (!bu_arg_number_from_str(&opt_msg, &grid[1], argv[0])) {
	nirt_core_err(nss, "%s\n", bu_vls_cstr(&opt_msg));
	bu_vls_free(&opt_msg);
	return -1;
    }
    argc--; argv++;
    if (argc) {
	if (!bu_arg_number_from_str(&opt_msg, &grid[2], argv[0])) {
	    nirt_core_err(nss, "%s\n", bu_vls_cstr(&opt_msg));
	    bu_vls_free(&opt_msg);
	    return -1;
	}
    } else {
	grid[2] = nss->i->vals->d_orig;
    }

    VSCALE(grid, grid, nss->i->local2base);
    nss->i->vals->h = grid[0];
    nss->i->vals->v = grid[1];
    nss->i->vals->d_orig = grid[2];
    _nirt_core_grid2targ(nss);

    return 0;
}


extern "C" int
_nirt_core_cmd_target_coor(void *ns, int argc, const char *argv[])
{
    vect_t target = VINIT_ZERO;
    struct bu_vls opt_msg = BU_VLS_INIT_ZERO;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	VMOVE(target, nss->i->vals->orig);
	VSCALE(target, target, nss->i->base2local);
	nirt_core_out(nss, "(x, y, z) = (%4.2f, %4.2f, %4.2f)\n", V3ARGS(target));
	return 0;
    }

    argc--; argv++;
    if (argc != 3) {
	nirt_core_err(nss, "Usage:  xyz %s\n", _nirt_core_get_desc_args("xyz"));
	return -1;
    }

    if (bu_arg_vector3_from_argv(target, 3, argv) != 3) {
	nirt_core_err(nss, "%s\n", bu_vls_cstr(&opt_msg));
	bu_vls_free(&opt_msg);
	return -1;
    }

    VSCALE(target, target, nss->i->local2base);
    VMOVE(nss->i->vals->orig, target);
    _nirt_core_targ2grid(nss);

    return 0;
}


extern "C" int
_nirt_core_cmd_shoot(void *ns, int argc, const char **UNUSED(argv))
{
    int i;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns || !nss->i->ap) return -1;

    if (argc != 1) {
	nirt_core_err(nss, "Usage:  s\n");
	return -1;
    }

    /* If we have no active rtip, we don't need to prep or shoot */
    if (!_nirt_core_get_rtip(nss)) {
	return 0;
    } else {
	if (nss->i->need_reprep) {
	    /* If we need to (re)prep, do it now. Failure is an error. */
	    if (_nirt_core_raytrace_prep(nss)) {
		nirt_core_err(nss, "Error: raytrace prep failed!\n");
		return -1;
	    }
	} else {
	    /* Based on current settings, tell the ap which rtip to use */
	    nss->i->ap->a_rt_i = _nirt_core_get_rtip(nss);
	    nss->i->ap->a_resource = _nirt_core_get_resource(nss);
	}
    }

    double bov = _nirt_core_backout(nss);
    for (i = 0; i < 3; ++i) {
	nss->i->vals->orig[i] = nss->i->vals->orig[i] + (bov * -1*(nss->i->vals->dir[i]));
	nss->i->ap->a_ray.r_pt[i] = nss->i->vals->orig[i];
	nss->i->ap->a_ray.r_dir[i] = nss->i->vals->dir[i];
    }

    nirt_core_debug_log(nss, NIRT_DEBUG_BACKOUT,
	    "Backing out %g units to (%g %g %g), shooting dir is (%g %g %g)\n",
	    bov * nss->i->base2local,
	    nss->i->ap->a_ray.r_pt[0] * nss->i->base2local,
	    nss->i->ap->a_ray.r_pt[1] * nss->i->base2local,
	    nss->i->ap->a_ray.r_pt[2] * nss->i->base2local,
	    V3ARGS(nss->i->ap->a_ray.r_dir));

    // TODO - any necessary initialization for data collection by callbacks
    _nirt_core_init_ovlp(nss);
    (void)rt_shootray(nss->i->ap);

    // Undo backout
    for (i = 0; i < 3; ++i) {
	nss->i->vals->orig[i] = nss->i->vals->orig[i] - (bov * -1*(nss->i->vals->dir[i]));
    }

    return 0;
}


extern "C" int
_nirt_core_cmd_backout(void *ns, int argc, const char *argv[])
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	nirt_core_out(nss, "backout = %d\n", nss->i->backout);
	return 0;
    }

    if (argc == 2 && BU_STR_EQUAL(argv[1], "0")) {
	nss->i->backout = 0;
	return 0;
    }
    if (argc == 2 && BU_STR_EQUAL(argv[1], "1")) {
	nss->i->backout = 1;
	return 0;
    }

    nirt_core_err(nss, "backout must be set to 0 (off) or 1 (on)\n");

    return -1;
}


extern "C" int
_nirt_core_cmd_color_plot(void *ns, int argc, const char *argv[])
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    argv++; argc--;

    if (!argc || argc == 3 || argc > 4) {
	nirt_core_err(nss, "Usage:  color %s\n", _nirt_core_get_desc_args("color"));
	return -1;
    }

    struct bu_color *c = NULL;
    if (BU_STR_EQUIV(argv[0], "odd"))
	c = &nss->color_odd;
    if (BU_STR_EQUIV(argv[0], "even"))
	c = &nss->color_even;
    if (BU_STR_EQUIV(argv[0], "gap") || BU_STR_EQUIV(argv[0], "void"))
	c = &nss->color_gap;
    if (BU_STR_EQUIV(argv[0], "ovlp") || BU_STR_EQUIV(argv[0], "overlap"))
	c = &nss->color_ovlp;

    if (!c) {
	nirt_core_err(nss, "Usage:  color %s\n", _nirt_core_get_desc_args("color"));
	return -1;
    }

    argv++; argc--;

    if (argc) {
	// More args - reading a color in
	int ret_c = bu_arg_color_from_argv(c, argc, argv);
	if (ret_c != 1 && ret_c != 3) {
	    nirt_core_err(nss, "Usage:  color %s\n", _nirt_core_get_desc_args("color"));
	    return -1;
	}
    }

    // Return the current color
    int rgb[3] = {0, 0, 0};
    if (!bu_color_to_rgb_ints(c, &rgb[RED], &rgb[GRN], &rgb[BLU]))
	return -1;
    nirt_core_out(nss, "%d %d %d\n", rgb[RED], rgb[GRN], rgb[BLU]);

    return 0;
}


extern "C" int
_nirt_core_cmd_use_air(void *ns, int argc, const char *argv[])
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    struct bu_vls optparse_msg = BU_VLS_INIT_ZERO;
    int use_air = 0;
    if (!ns) return -1;
    if (argc == 1) {
	nirt_core_out(nss, "use_air = %d\n", nss->i->use_air);
	return 0;
    }
    if (argc > 2) {
	nirt_core_err(nss, "Usage:  useair %s\n", _nirt_core_get_desc_args("useair"));
	return -1;
    }
    if (!bu_arg_integer_from_str(&optparse_msg, &use_air, argv[1], 0)) {
	nirt_core_err(nss, "Error reading useair value: %s\n\nUsage:  useair %s\n", bu_vls_cstr(&optparse_msg), _nirt_core_get_desc_args("useair"));
	bu_vls_free(&optparse_msg);
	return -1;
    }
    bu_vls_free(&optparse_msg);
    if (nss->i->use_air != use_air)
	nss->i->need_reprep = 1;
    nss->i->use_air = use_air;
    return 0;
}


extern "C" int
_nirt_core_cmd_units(void *ns, int argc, const char *argv[])
{
    double ncv = 0.0;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	nirt_core_out(nss, "units = '%s'\n", bu_units_string(nss->i->local2base));
	return 0;
    }

    if (argc > 2) {
	nirt_core_err(nss, "Usage:  units %s\n", _nirt_core_get_desc_args("units"));
	return -1;
    }

    if (BU_STR_EQUAL(argv[1], "default")) {
	nss->i->base2local = nss->i->dbip->dbi_base2local;
	nss->i->local2base = nss->i->dbip->dbi_local2base;
	return 0;
    }

    ncv = bu_units_conversion(argv[1]);
    if (ncv <= 0.0) {
	nirt_core_err(nss, "Invalid unit specification: '%s'\n", argv[1]);
	return -1;
    }
    nss->i->base2local = 1.0/ncv;
    nss->i->local2base = ncv;

    return 0;
}


extern "C" int
_nirt_core_cmd_do_overlap_claims(void *ns, int argc, const char *argv[])
{
    int valid_specification = 0;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	switch (nss->i->overlap_claims) {
	    case NIRT_CLI_OVLP_RESOLVE:
		nirt_core_out(nss, "resolve (0)\n");
		return 0;
	    case NIRT_CLI_OVLP_REBUILD_FASTGEN:
		nirt_core_out(nss, "rebuild_fastgen (1)\n");
		return 0;
	    case NIRT_CLI_OVLP_REBUILD_ALL:
		nirt_core_out(nss, "rebuild_all (2)\n");
		return 0;
	    case NIRT_CLI_OVLP_RETAIN:
		nirt_core_out(nss, "retain (3)\n");
		return 0;
	    default:
		nirt_core_err(nss, "Error: overlap_clams is set to invalid value %d\n", nss->i->overlap_claims);
		return -1;
	}
    }

    if (argc > 2) {
	nirt_core_err(nss, "Usage:  overlap_claims %s\n", _nirt_core_get_desc_args("overlap_claims"));
	return -1;
    }

    if (BU_STR_EQUAL(argv[1], "resolve") || BU_STR_EQUAL(argv[1], "0")) {
	nss->i->overlap_claims = NIRT_CLI_OVLP_RESOLVE;
	valid_specification = 1;
    }
    if (BU_STR_EQUAL(argv[1], "rebuild_fastgen") || BU_STR_EQUAL(argv[1], "1")) {
	nss->i->overlap_claims = NIRT_CLI_OVLP_REBUILD_FASTGEN;
	valid_specification = 1;
    }
    if (BU_STR_EQUAL(argv[1], "rebuild_all") || BU_STR_EQUAL(argv[1], "2")) {
	nss->i->overlap_claims = NIRT_CLI_OVLP_REBUILD_ALL;
	valid_specification = 1;
    }
    if (BU_STR_EQUAL(argv[1], "retain") || BU_STR_EQUAL(argv[1], "3")) {
	nss->i->overlap_claims = NIRT_CLI_OVLP_RETAIN;
	valid_specification = 1;
    }

    if (!valid_specification) {
	nirt_core_err(nss, "Error: Invalid overlap_claims specification: '%s'\n", argv[1]);
	return -1;
    }

    if (nss->i->rtip) nss->i->rtip->rti_save_overlaps = (nss->i->overlap_claims > 0);
    if (nss->i->rtip_air) nss->i->rtip_air->rti_save_overlaps = (nss->i->overlap_claims > 0);

    return 0;
}


extern "C" int
_nirt_core_cmd_format_output(void *ns, int argc, const char **argv)
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    char type;
    if (!ns) return -1;

    if (argc < 2 || strlen(argv[1]) != 1 || BU_STR_EQUAL(argv[1], "?")) {
	// TODO - need a *much* better help for fmt
	nirt_core_err(nss, "Usage:  fmt %s\n", _nirt_core_get_desc_args("fmt"));
	return -1;
    }

    type = argv[1][0];
    if (!strchr(NIRT_OUTPUT_TYPE_SPECIFIERS, type)) {
	nirt_core_err(nss, "Error: unknown fmt type %c\n", type);
	return -1;
    }

    argc--; argv++;
    if (argc == 1) {
	// print out current fmt str for the specified type
	struct bu_vls ostr = BU_VLS_INIT_ZERO;
	switch (type) {
	    case 'r':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.ray);
		break;
	    case 'h':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.head);
		break;
	    case 'p':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.part);
		break;
	    case 'f':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.foot);
		break;
	    case 'm':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.miss);
		break;
	    case 'o':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.ovlp);
		break;
	    case 'g':
		_nirt_core_print_fmt_str(&ostr, nss->i->fmt.gap);
		break;
	    default:
		nirt_core_err(nss, "Error: unknown fmt type %s\n", argv[1]);
		return -1;
		break;
	}
	nirt_core_out(nss, "%s\n", bu_vls_cstr(&ostr));
	bu_vls_free(&ostr);
	return 0;
    }

    argc--; argv++;
    if (argc) {

	int ac_prev = 0;
	int fmt_cnt = 0;
	int fmt_sp_count = 0;
	std::vector<std::pair<std::string,std::string> > fmt_tmp;
	const char *fmtstr = argv[0];
	char **fmts = NULL;

	/* Empty format strings are easy */
	if (strlen(argv[0]) == 0 || BU_STR_EQUAL(argv[0], "\042\042") || BU_STR_EQUAL(argv[0], "''")) {
	    goto set_fmt;
	}

	/* We now must take the format string and do a lot of validation on it so we
	 * can safely use it to dynamically format output.  This is a classic problem in C:
	 * CWE-134: Use of Externally-Controlled Format String. See
	 * http://cwe.mitre.org/data/definitions/134.html for more details. */

	if ((fmt_cnt = _nirt_core_split_fmt(fmtstr, &fmts)) <= 0) {
	    nirt_core_err(nss, "Error: failure parsing format string \042%s\042\n", fmtstr);
	    return -1;
	}
	argc--; argv++;

	for (int i = 0; i < fmt_cnt; i++) {
	    unsigned int fc = _nirt_core_fmt_sp_cnt(fmts[i]);
	    const char *key = NULL;
	    if (fc > 0) {
		std::string fs;
		if (!argc) {
		    nirt_core_err(nss, "Error: failure parsing format string \042%s\042 - missing value for format specifier in substring \042%s\042\n", fmtstr, fmts[i]);
		    return -1;
		}
		key = argv[0];
		fmt_sp_count++;

		// Get fmt_sp substring and perform validation with the matching NIRT value key
		if (_nirt_core_fmt_sp_get(nss, fmts[i], fs)) return -1;
		if (_nirt_core_fmt_sp_validate(nss, fs)) return -1;
		if (_nirt_core_fmt_sp_key_check(nss, key, fs)) return -1;

		argc--; argv++;
	    }
	    if (key) {
		fmt_tmp.push_back(std::make_pair(std::string(fmts[i]), std::string(key)));
	    } else {
		/* If there are no format specifiers, we don't need any key */
		fmt_tmp.push_back(std::make_pair(std::string(fmts[i]), ""));
	    }
	}

	/* we don't care about leftovers if they're empty (looks like
	 * bu_argv_from_string can empty argv strings...) */
	ac_prev = 0;
	while (argc > 0 && ac_prev != argc) {
	    if (!strlen(argv[0])) {
		ac_prev = argc;
		argc--; argv++;
	    } else {
		ac_prev = argc;
	    }
	}

	/* If we *do* have leftover we we care about, error out */
	if (argc) {
	    nirt_core_err(nss, "Error: fmt string \042%s\042 has %d format %s, but has %d %s specified\n", fmtstr, fmt_sp_count, (fmt_sp_count == 1) ? "specifier" : "specifiers", fmt_sp_count + argc, ((fmt_sp_count + argc) == 1) ? "key" : "keys");
	    return -1;
	}

	/* OK, validation passed - we should be good.  Scrub and replace pre-existing
	 * formatting instructions with the new. */
set_fmt:
	switch (type) {
	    case 'r':
		nss->i->fmt.ray.clear();
		nss->i->fmt.ray = fmt_tmp;
		break;
	    case 'h':
		nss->i->fmt.head.clear();
		nss->i->fmt.head = fmt_tmp;
		break;
	    case 'p':
		nss->i->fmt.part.clear();
		nss->i->fmt.part = fmt_tmp;
		break;
	    case 'f':
		nss->i->fmt.foot.clear();
		nss->i->fmt.foot = fmt_tmp;
		break;
	    case 'm':
		nss->i->fmt.miss.clear();
		nss->i->fmt.miss = fmt_tmp;
		break;
	    case 'o':
		nss->i->fmt.ovlp.clear();
		nss->i->fmt.ovlp = fmt_tmp;
		break;
	    case 'g':
		nss->i->fmt.gap.clear();
		nss->i->fmt.gap = fmt_tmp;
		break;
	    default:
		nirt_core_err(nss, "Error: unknown fmt type %s\n", argv[1]);
		return -1;
		break;
	}
    }

    return 0;
}


extern "C" int
_nirt_core_cmd_plotfile(void *ns, int argc, const char **argv)
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    argc--; argv++;

    if (argc > 1) {
	nirt_core_err(nss, "Usage:  plotfile %s\n", _nirt_core_get_desc_args("plotfile"));
	return -1;
    }

    if (argc) {
	bu_vls_trunc(&nss->plotfile, 0);
	size_t length = strlen(argv[0]);
	if (length >= 2 && argv[0][0] == '"' && argv[0][length - 1] == '"')
	    bu_vls_decode(&nss->plotfile, argv[0]);
	else
	    bu_vls_strcpy(&nss->plotfile, argv[0]);
    }


    nirt_core_out(nss, "%s\n", bu_vls_cstr(&nss->plotfile));

    return 0;
}


extern "C" int
_nirt_core_cmd_print_item(void *ns, int argc, const char **argv)
{
    int i = 0;
    struct bu_vls oval = BU_VLS_INIT_ZERO;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    if (argc == 1) {
	nirt_core_err(nss, "Usage:  print %s\n", _nirt_core_get_desc_args("print"));
	return 0;
    }

    argc--; argv++;

    for (i = 0; i < argc; i++) {
	const char *val_type = bu_avs_get(nss->i->val_types, argv[i]);
	bu_vls_trunc(&oval, 0);
	if (!val_type) {
	    nirt_core_err(nss, "Error: item %s is not a valid NIRT value key\n", argv[i]);
	    bu_vls_free(&oval);
	    return -1;
	}
	if (BU_STR_EQUAL(val_type, "INT")) {
	    _nirt_core_print_fmt_substr(nss, &oval, "%d", argv[i], nss->i->vals, nss->i->base2local);
	    nirt_core_out(nss, "%s\n", bu_vls_cstr(&oval));
	    continue;
	}
	if (BU_STR_EQUAL(val_type, "FLOAT") || BU_STR_EQUAL(val_type, "FNOUNIT")) {
	    _nirt_core_print_fmt_substr(nss, &oval, "%g", argv[i], nss->i->vals, nss->i->base2local);
	    nirt_core_out(nss, "%s\n", bu_vls_cstr(&oval));
	    continue;
	}
	if (BU_STR_EQUAL(val_type, "STRING")) {
	    _nirt_core_print_fmt_substr(nss, &oval, "%s", argv[i], nss->i->vals, nss->i->base2local);
	    nirt_core_out(nss, "%s\n", bu_vls_cstr(&oval));
	    continue;
	}
	nirt_core_err(nss, "Error: item %s has unknown value type %s\n", argv[i], val_type);
	bu_vls_free(&oval);
	return -1;
    }

    bu_vls_free(&oval);
    return 0;
}


extern "C" int
_nirt_core_cmd_debug(void *ns, int argc, const char **argv)
{
    int ret = 0;
    struct bu_vls msg_out = BU_VLS_INIT_ZERO;
    struct bu_vls msg_err = BU_VLS_INIT_ZERO;

    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;

    ret = debug_cmd(&msg_out, &msg_err, argc, argv);

    if (bu_vls_strlen(&msg_err)) {
	nirt_core_err(nss, "%s", bu_vls_cstr(&msg_err));
    }

    if (bu_vls_strlen(&msg_out)) {
	nirt_core_out(nss, "%s", bu_vls_cstr(&msg_out));
    }

    bu_vls_free(&msg_err);
    bu_vls_free(&msg_out);
    return ret;
}


extern "C" int
nirt_core_flush_plot(struct nirt_core_state *ns)
{
    if (bu_vls_strlen(&ns->plotfile)) {
	FILE *fp = fopen(bu_vls_cstr(&ns->plotfile), "wb");
	if (!fp) {
	    nirt_core_err(ns, "Unable to open plot file: %s\n", bu_vls_cstr(&ns->plotfile));
	    return -1;
	}
	bv_plot_vlblock(fp, ns->i->segs);
	int failed = ferror(fp);
	if (fclose(fp) != 0)
	    failed = 1;
	if (failed) {
	    nirt_core_err(ns, "Unable to write plot file: %s\n", bu_vls_cstr(&ns->plotfile));
	    return -1;
	}
    }
    return 0;
}


extern "C" int
_nirt_core_cmd_quit(void *nsv, int UNUSED(argc), const char **UNUSED(argv))
{
    struct nirt_core_state *ns = (struct nirt_core_state *)nsv;
    if (nirt_core_flush_plot(ns) < 0)
	return -1;
    nirt_core_msg(ns, "Quitting...\n");
    return 1;
}


extern "C" int
_nirt_core_cmd_show_menu(void *ns, int UNUSED(argc), const char **UNUSED(argv))
{
    int longest = 0; // must be int for $*
    const struct nirt_cmd_desc *d;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;

    if (!ns)
	return -1;

    for (d = nirt_descs; d->cmd != NULL; d++) {
	size_t l = strlen(d->cmd);
	if (l > (size_t)longest)
	    longest = (int)l;
    }
    for (d = nirt_descs; d->cmd != NULL; d++) {
	nirt_core_out(nss, "%*s %s\n", longest, d->cmd, d->desc);
    }

    return 0;
}


extern "C" int
_nirt_core_cmd_draw(void *ns, int argc, const char *argv[])
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns || argc < 2) return -1;
    size_t orig_size = nss->i->active_paths.size();
    for (int i = 1; i < argc; i++) {
	if (std::find(nss->i->active_paths.begin(), nss->i->active_paths.end(), argv[i]) == nss->i->active_paths.end()) {
	    nss->i->active_paths.push_back(argv[i]);
	}
    }
    if (nss->i->active_paths.size() != orig_size) nss->i->need_reprep = 1;
    return 0;
}


extern "C" int
_nirt_core_cmd_erase(void *ns, int argc, const char **argv)
{
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns || argc < 2) return -1;
    size_t orig_size = nss->i->active_paths.size();
    for (int i = 1; i < argc; i++) {
	std::vector<std::string>::iterator v_it = std::find(nss->i->active_paths.begin(), nss->i->active_paths.end(), argv[i]);
	if (v_it != nss->i->active_paths.end()) {
	    nss->i->active_paths.erase(v_it);
	}
    }
    if (nss->i->active_paths.size() != orig_size) nss->i->need_reprep = 1;
    return 0;
}


extern "C" int
_nirt_core_cmd_state(void *ns, int argc, const char *argv[])
{
    int rgb[3] = {0, 0, 0};
    struct bu_vls optmsg = BU_VLS_INIT_ZERO;
    struct nirt_core_state *nss = (struct nirt_core_state *)ns;
    if (!ns) return -1;
    if (argc == 1) {
	// TODO
	return 0;
    }
    argc--; argv++;
    if (BU_STR_EQUAL(argv[0], "oddcolor")) {
	if (argc == 1) {
	    if (!bu_color_to_rgb_ints(&nss->color_odd, &rgb[RED], &rgb[GRN], &rgb[BLU]))
		return -1;
	    nirt_core_out(nss, "%d %d %d\n", rgb[RED], rgb[GRN], rgb[BLU]);
	    return 0;
	}
	if (bu_arg_color_from_argv(&nss->color_odd, argc - 1, argv + 1) != argc - 1) {
	    nirt_core_err(nss, "Error parsing color");
	    for (int i = 0; i < argc; i++) {nirt_core_err(nss, " %s", argv[i]);}
	    nirt_core_err(nss, ": %s\n", bu_vls_cstr(&optmsg));
	    bu_vls_free(&optmsg);
	    return -1;
	}
    }
    if (BU_STR_EQUAL(argv[0], "evencolor")) {
	if (argc == 1) {
	    if (!bu_color_to_rgb_ints(&nss->color_even, &rgb[RED], &rgb[GRN], &rgb[BLU]))
		return -1;
	    nirt_core_out(nss, "%d %d %d\n", rgb[RED], rgb[GRN], rgb[BLU]);
	    return 0;
	}
	if (bu_arg_color_from_argv(&nss->color_even, argc - 1, argv + 1) != argc - 1) {
	    nirt_core_err(nss, "Error parsing color");
	    for (int i = 0; i < argc; i++) {nirt_core_err(nss, " %s", argv[i]);}
	    nirt_core_err(nss, ": %s\n", bu_vls_cstr(&optmsg));
	    bu_vls_free(&optmsg);
	    return -1;
	}

    }
    if (BU_STR_EQUAL(argv[0], "voidcolor")) {
	if (argc == 1) {
	    if (!bu_color_to_rgb_ints(&nss->color_gap, &rgb[RED], &rgb[GRN], &rgb[BLU])) return -1;
	    nirt_core_out(nss, "%d %d %d\n", rgb[RED], rgb[GRN], rgb[BLU]);
	    return 0;
	}
	if (bu_arg_color_from_argv(&nss->color_gap, argc - 1, argv + 1) != argc - 1) {
	    nirt_core_err(nss, "Error parsing color");
	    for (int i = 0; i < argc; i++) {nirt_core_err(nss, " %s", argv[i]);}
	    nirt_core_err(nss, ": %s\n", bu_vls_cstr(&optmsg));
	    bu_vls_free(&optmsg);
	    return -1;
	}

    }
    if (BU_STR_EQUAL(argv[0], "overlapcolor")) {
	if (argc == 1) {
	    if (!bu_color_to_rgb_ints(&nss->color_ovlp, &rgb[RED], &rgb[GRN], &rgb[BLU])) return -1;
	    nirt_core_out(nss, "%d %d %d\n", rgb[RED], rgb[GRN], rgb[BLU]);
	    return 0;
	}
	if (bu_arg_color_from_argv(&nss->color_ovlp, argc - 1, argv + 1) != argc - 1) {
	    nirt_core_err(nss, "Error parsing color");
	    for (int i = 0; i < argc; i++) {nirt_core_err(nss, " %s", argv[i]);}
	    nirt_core_err(nss, ": %s\n", bu_vls_cstr(&optmsg));
	    bu_vls_free(&optmsg);
	    return -1;
	}
    }


    if (BU_STR_EQUAL(argv[0], "plot_overlaps")) {
	if (argc == 1) {
	    nirt_core_out(nss, "%d", nss->i->plot_overlaps);
	    return 0;
	}
	if (argc == 2 && BU_STR_EQUAL(argv[1], "0")) {
	    nss->i->plot_overlaps = 0;
	    return 0;
	}
	if (argc == 2 && BU_STR_EQUAL(argv[1], "1")) {
	    nss->i->plot_overlaps = 1;
	    return 0;
	}
	nirt_core_err(nss, "Error - valid plot_overlaps values are 0 or 1");
	return -1;
    }

    if (BU_STR_EQUAL(argv[0], "out_accumulate")) {
	int setting = 0;
	if (argc == 1) {
	    nirt_core_out(nss, "%d\n", nss->i->out_accumulate);
	    return 0;
	}
	if (argc != 2 || !bu_arg_integer_from_str(&optmsg, &setting, argv[1], 0)) {
	    nirt_core_err(nss, "Error parsing out_accumulate value: %s\n",
		    bu_vls_cstr(&optmsg));
	    bu_vls_free(&optmsg);
	    return -1;
	}
	nss->i->out_accumulate = setting;
	return 0;
    }
    if (BU_STR_EQUAL(argv[0], "err_accumulate")) {
	int setting = 0;
	if (argc == 1) {
	    nirt_core_out(nss, "%d\n", nss->i->err_accumulate);
	    return 0;
	}
	if (argc != 2 || !bu_arg_integer_from_str(&optmsg, &setting, argv[1], 0)) {
	    nirt_core_err(nss, "Error parsing err_accumulate value: %s\n",
		    bu_vls_cstr(&optmsg));
	    bu_vls_free(&optmsg);
	    return -1;
	}
	nss->i->err_accumulate = setting;
	return 0;
    }
    if (BU_STR_EQUAL(argv[0], "model_bounds")) {
	if (argc != 1) {
	    nirt_core_err(nss, "TODO - state cmd help\n");
	    return -1;
	}
	if (nss->i->need_reprep) {
	    if (_nirt_core_raytrace_prep(nss)) {
		nirt_core_err(nss, "Error: raytrace prep failed!\n");
		return -1;
	    }
	}
	if (nss->i->ap->a_rt_i) {
	    double base2local = nss->i->ap->a_rt_i->rti_dbip->dbi_base2local;
	    nirt_core_out(nss, "model_min = (%g, %g, %g)    model_max = (%g, %g, %g)\n",
		    nss->i->ap->a_rt_i->mdl_min[X] * base2local,
		    nss->i->ap->a_rt_i->mdl_min[Y] * base2local,
		    nss->i->ap->a_rt_i->mdl_min[Z] * base2local,
		    nss->i->ap->a_rt_i->mdl_max[X] * base2local,
		    nss->i->ap->a_rt_i->mdl_max[Y] * base2local,
		    nss->i->ap->a_rt_i->mdl_max[Z] * base2local);
	} else {
	    nirt_core_out(nss, "model_min = (0, 0, 0)    model_max = (0, 0, 0)\n");
	}
	return 0;
    }
    if (BU_STR_EQUAL(argv[0], "-d")) {
	struct bu_vls dumpstr = BU_VLS_INIT_ZERO;
	bu_vls_printf(&dumpstr, "#  file created by the dump command of nirt\n");
	bu_vls_printf(&dumpstr, "xyz %g %g %g\n", V3ARGS(nss->i->vals->orig));
	bu_vls_printf(&dumpstr, "dir %g %g %g\n", V3ARGS(nss->i->vals->dir));
	bu_vls_printf(&dumpstr, "useair %d\n", nss->i->use_air);
	bu_vls_printf(&dumpstr, "units %s\n", bu_units_string(nss->i->local2base));
	bu_vls_printf(&dumpstr, "overlap_claims ");
	switch (nss->i->overlap_claims) {
	    case NIRT_CLI_OVLP_RESOLVE:
		bu_vls_printf(&dumpstr, "resolve\n");
		break;
	    case NIRT_CLI_OVLP_REBUILD_FASTGEN:
		bu_vls_printf(&dumpstr, "rebuild_fastgen\n");
		break;
	    case NIRT_CLI_OVLP_REBUILD_ALL:
		bu_vls_printf(&dumpstr, "rebuild_all\n");
		break;
	    case NIRT_CLI_OVLP_RETAIN:
		bu_vls_printf(&dumpstr, "retain\n");
		break;
	    default:
		bu_vls_printf(&dumpstr, "error: invalid overlap_clams value %d\n", nss->i->overlap_claims);
		break;
	}
	struct bu_vls ostr = BU_VLS_INIT_ZERO;
	_nirt_core_print_fmt_cmd(&ostr, 'r', nss->i->fmt.ray);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	_nirt_core_print_fmt_cmd(&ostr, 'h', nss->i->fmt.head);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	_nirt_core_print_fmt_cmd(&ostr, 'p', nss->i->fmt.part);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	_nirt_core_print_fmt_cmd(&ostr, 'f', nss->i->fmt.foot);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	_nirt_core_print_fmt_cmd(&ostr, 'm', nss->i->fmt.miss);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	_nirt_core_print_fmt_cmd(&ostr, 'o', nss->i->fmt.ovlp);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	_nirt_core_print_fmt_cmd(&ostr, 'g', nss->i->fmt.gap);
	bu_vls_printf(&dumpstr, "%s", bu_vls_cstr(&ostr));
	nirt_core_out(nss, "%s", bu_vls_cstr(&dumpstr));
	bu_vls_free(&dumpstr);
	bu_vls_free(&ostr);
    }

    return 0;
}


extern "C" int
_nirt_core_cmd_deprecated(void *UNUSED(ns), int UNUSED(argc), const char **argv)
{
    bu_log("DEPRECATION WARNING: command '%s' is deprecated and scheduled for removal.\nPlease update your nirt scripts.\n", argv[0]);
    return 0;
}


const struct bu_cmdtab _nirt_core_cmds[] = {
    { "?",              _nirt_core_cmd_show_menu},
    { "ae",             _nirt_core_cmd_az_el},
    { "attr",           _nirt_core_cmd_attr},
    { "backout",        _nirt_core_cmd_backout},
    { "center",         _nirt_core_cmd_target_coor},
    { "color",          _nirt_core_cmd_color_plot},
    { "debug",          _nirt_core_cmd_debug},
    { "diff",           _nirt_core_cmd_diff},
    { "dir",            _nirt_core_cmd_dir_vect},
    { "draw",           _nirt_core_cmd_draw},
    { "erase",          _nirt_core_cmd_erase},
    { "fmt",            _nirt_core_cmd_format_output},
    { "hv",             _nirt_core_cmd_grid_coor},
    { "overlap_claims", _nirt_core_cmd_do_overlap_claims},
    { "plotfile",       _nirt_core_cmd_plotfile},
    { "print",          _nirt_core_cmd_print_item},
    { "bot_minpieces",  _nirt_core_cmd_deprecated},
    { "q",              _nirt_core_cmd_quit},
    { "s",              _nirt_core_cmd_shoot},
    { "state",          _nirt_core_cmd_state},
    { "units",          _nirt_core_cmd_units},
    { "useair",         _nirt_core_cmd_use_air},
    { "xyz",            _nirt_core_cmd_target_coor},
    { (char *)NULL,     NULL}
};




/* Parse command line command and execute */
static int
_nirt_core_exec_cmd(struct nirt_core_state *ns, const char *cmdstr)
{
    int ac = 0;
    int ac_max = 0;
    int i = 0;
    int ret = 0;
    char **av = NULL;
    size_t q_start, q_end, pos, cmt;
    std::string entry;
    if (!ns || !cmdstr || strlen(cmdstr) > entry.max_size()) return -1;
    std::string s(cmdstr);
    std::stringstream ss(s);

    // get an upper limit on the size of argv
    while (std::getline(ss, entry, ' '))
	ac_max++;
    ss.clear();
    ss.seekg(0, ss.beg);

    /* If part of the line is commented, skip that part */
    cmt = _nirt_core_find_first_unescaped(s, "#", 0);
    if (cmt != std::string::npos) {
	s.erase(cmt);
    }

    _nirt_core_trim_whitespace(s);
    if (!s.length())
	return 0;

    /* Start by initializing the position markers for quoted substrings. */
    q_start = _nirt_core_find_first_unescaped(s, "\042", 0);
    q_end = (q_start != std::string::npos) ? _nirt_core_find_first_unescaped(s, "\042", q_start + 1) : std::string::npos;

    /* get an argc/argv array for bu_cmd style command execution */
    av = (char **)bu_calloc(ac_max+1, sizeof(char *), "av");

    pos = 0; ac = 0;
    while ((pos = s.find_first_of(" \t", pos)) != std::string::npos) {
	/* If we're inside matched quotes, only an un-escaped quote char means
	 * anything */
	if (q_end != std::string::npos && pos > q_start && pos < q_end) {
	    pos = q_end + 1;
	    continue;
	}
	/* Extract and operate on the command specific subset string */
	std::string cmd = s.substr(0, pos);
	if (cmd.find_first_not_of(" \t") != std::string::npos) {
	    av[ac] = bu_strdup(cmd.c_str());
	    ac++;
	}

	/* Prepare the rest of the script string for processing */
	s.erase(0, pos + 1);
	q_start = _nirt_core_find_first_unescaped(s, "\042", 0);
	q_end = (q_start != std::string::npos) ? _nirt_core_find_first_unescaped(s, "\042", q_start + 1) : std::string::npos;
	pos = 0;
    }
    if (s.length() > 0) {
	av[ac] = bu_strdup(s.c_str());
	ac++;
    }
    av[ac] = NULL;

    if (bu_cmd(_nirt_core_cmds, ac, (const char **)av, 0, (void *)ns, &ret) != BRLCAD_OK) ret = -1;

    for (i = 0; i < ac_max; i++) {
	if (av[i]) bu_free(av[i], "free av str");
    }
    bu_free(av, "free av array");
    return ret;
}

/* Parse command line script into individual commands, and run
 * the supplied callback on each command. The semicolon ';' char
 * denotes the end of one command and the beginning of another, unless
 * the semicolon is inside single or double quotes*/
static int
_nirt_core_parse_script(struct nirt_core_state *ns, const char *script)
{
    if (!ns || !script) return -1;
    int ret = 0;
    std::string s(script);
    std::string cmd;
    struct bu_vls tcmd = BU_VLS_INIT_ZERO;
    size_t pos = 0;
    size_t q_start, q_end, cmt;

    /* If part of the line is commented, skip that part */
    cmt = _nirt_core_find_first_unescaped(s, "#", 0);
    if (cmt != std::string::npos) {
	s.erase(cmt);
    }

    _nirt_core_trim_whitespace(s);
    if (!s.length()) return 0;

    /* Start by initializing the position markers for quoted substrings. */
    q_start = _nirt_core_find_first_unescaped(s, "\042", 0);
    q_end = (q_start != std::string::npos) ? _nirt_core_find_first_unescaped(s, "\042", q_start + 1) : std::string::npos;

    /* Slice and dice to get individual commands. */
    while ((pos = _nirt_core_find_first_unquoted(s, ";", pos)) != std::string::npos) {
	/* If we're inside matched quotes, only an un-escaped quote char means
	 * anything */
	if (q_end != std::string::npos && pos > q_start && pos < q_end) {
	    pos = q_end + 1;
	    continue;
	}
	/* Extract and operate on the command specific subset string */
	cmd = s.substr(0, pos);
	bu_vls_sprintf(&tcmd, "%s", cmd.c_str());
	bu_vls_trimspace(&tcmd);
	if (bu_vls_strlen(&tcmd) > 0) {
	    if (strchr(bu_vls_cstr(&tcmd), ';')) {
		ret = _nirt_core_parse_script(ns, bu_vls_cstr(&tcmd));
	    } else {
		ret = _nirt_core_exec_cmd(ns, bu_vls_cstr(&tcmd));
	    }
	    if (ret) goto nps_done;
	}

	/* Prepare the rest of the script string for processing */
	s.erase(0, pos + 1);
	q_start = _nirt_core_find_first_unescaped(s, "\042", 0);
	q_end = (q_start != std::string::npos) ? _nirt_core_find_first_unescaped(s, "\042", q_start + 1) : std::string::npos;
	pos = 0;
    }

    /* If there's anything left over, it's a tailing command or a single command */
    bu_vls_sprintf(&tcmd, "%s", s.c_str());
    bu_vls_trimspace(&tcmd);
    if (bu_vls_strlen(&tcmd) > 0) {
	ret = _nirt_core_exec_cmd(ns, bu_vls_cstr(&tcmd));
    }

nps_done:
    bu_vls_free(&tcmd);
    return ret;
}


//////////////////////////
/* Public API functions */
//////////////////////////

static const char *nirt_cmd_tbl_defs =
"x_orig,         FLOAT,         Ray origin X coordinate,"
"y_orig,         FLOAT,         Ray origin Y coordinate,"
"z_orig,         FLOAT,         Ray origin Z coordinate,"
"h,              FLOAT,         ,"
"v,              FLOAT,         ,"
"d_orig,         FLOAT,         ,"
"x_dir,          FNOUNIT,       Ray direction unit vector x component,"
"y_dir,          FNOUNIT,       Ray direction unit vector y component,"
"z_dir,          FNOUNIT,       Ray direction unit vector z component,"
"a,              FNOUNIT,       Azimuth,"
"e,              FNOUNIT,       Elevation,"
"x_in,           FLOAT,         ,"
"y_in,           FLOAT,         ,"
"z_in,           FLOAT,         ,"
"d_in,           FLOAT,         ,"
"x_out,          FLOAT,         ,"
"y_out,          FLOAT,         ,"
"z_out,          FLOAT,         ,"
"d_out,          FLOAT,         ,"
"los,            FLOAT,         ,"
"scaled_los,     FLOAT,         ,"
"path_name,      STRING,        ,"
"reg_name,       STRING,        ,"
"reg_id,         INT,           ,"
"obliq_in,       FNOUNIT,       ,"
"obliq_out,      FNOUNIT,       ,"
"nm_x_in,        FNOUNIT,       ,"
"nm_y_in,        FNOUNIT,       ,"
"nm_z_in,        FNOUNIT,       ,"
"nm_d_in,        FNOUNIT,       ,"
"nm_h_in,        FNOUNIT,       ,"
"nm_v_in,        FNOUNIT,       ,"
"nm_x_out,       FNOUNIT,       ,"
"nm_y_out,       FNOUNIT,       ,"
"nm_z_out,       FNOUNIT,       ,"
"nm_d_out,       FNOUNIT,       ,"
"nm_h_out,       FNOUNIT,       ,"
"nm_v_out,       FNOUNIT,       ,"
"ov_reg1_name,   STRING,        ,"
"ov_reg1_id,     INT,           ,"
"ov_reg2_name,   STRING,        ,"
"ov_reg2_id,     INT,           ,"
"ov_sol_in,      STRING,        ,"
"ov_sol_out,     STRING,        ,"
"ov_los,         FLOAT,         ,"
"ov_x_in,        FLOAT,         ,"
"ov_y_in,        FLOAT,         ,"
"ov_z_in,        FLOAT,         ,"
"ov_d_in,        FLOAT,         ,"
"ov_x_out,       FLOAT,         ,"
"ov_y_out,       FLOAT,         ,"
"ov_z_out,       FLOAT,         ,"
"ov_d_out,       FLOAT,         ,"
"surf_num_in,    INT,           ,"
"surf_num_out,   INT,           ,"
"claimant_count, INT,           ,"
"claimant_list,  STRING,        ,"
"claimant_listn, STRING,        ,"
"attributes,     STRING,        ,"
"x_gap_in,       FLOAT,         ,"
"y_gap_in,       FLOAT,         ,"
"z_gap_in,       FLOAT,         ,"
"gap_los,        FLOAT,         ,"
"nirt_cmd,       STRING,        ,";

extern "C" int
nirt_core_init(struct nirt_core_state *ns)
{
    struct nirt_core_state_impl *n = NULL;

    if (!ns) return -1;

    bu_vls_init(&ns->nirt_cmd);
    bu_vls_init(&ns->nirt_format_file);
    bu_vls_init(&ns->plotfile);

    /* Get memory */
    n = new nirt_core_state_impl;
    ns->i = n;
    n->overlap_claims = NIRT_CLI_OVLP_RESOLVE;

    /* Strictly speaking these initializations are more
     * than an "alloc" function needs to do, but we want
     * a nirt state to be "functional" even though it
     * is not set up with a database (it's true/proper
     * initialization.)*/
    struct bu_color cyan = BU_COLOR_CYAN;
    struct bu_color yellow = BU_COLOR_YELLOW;
    struct bu_color purple = BU_COLOR_PURPLE;
    struct bu_color white = BU_COLOR_WHITE;
    BU_COLOR_CPY(&ns->color_odd, &cyan);
    BU_COLOR_CPY(&ns->color_even, &yellow);
    BU_COLOR_CPY(&ns->color_gap, &purple);
    BU_COLOR_CPY(&ns->color_ovlp, &white);

    n->print_header = 0;
    n->print_ident_flag = 0;

    BU_GET(n->out, struct bu_vls);
    bu_vls_init(n->out);
    n->out_accumulate = 0;
    BU_GET(n->msg, struct bu_vls);
    bu_vls_init(n->msg);
    BU_GET(n->err, struct bu_vls);
    bu_vls_init(n->err);
    n->err_accumulate = 0;
    BU_LIST_INIT(&(n->s_vlist));
    n->segs = bv_vlblock_init(&(n->s_vlist), 32);
    n->plot_overlaps = 1;
    n->ret = 0;

    n->h_state = NULL;
    n->h_out = NULL;
    n->h_msg = NULL;
    n->h_err = NULL;
    n->h_segs = NULL;
    n->h_objs = NULL;
    n->h_frmts = NULL;
    n->h_view = NULL;

    n->base2local = 0.0;
    n->local2base = 0.0;
    n->use_air = 0;
    n->backout = 1;

    n->b_state = false;
    n->b_segs = false;
    n->b_objs = false;
    n->b_frmts = false;
    n->b_view = false;

    BU_GET(n->ap, struct application);
    n->dbip = DBI_NULL;
    BU_GET(n->res, struct resource);
    BU_GET(n->res_air, struct resource);
    n->rtip = RTI_NULL;
    n->rtip_air = RTI_NULL;
    n->need_reprep = 1;

    BU_GET(n->val_types, struct bu_attribute_value_set);
    BU_GET(n->val_docs, struct bu_attribute_value_set);
    bu_avs_init_empty(n->val_types);
    bu_avs_init_empty(n->val_docs);

    BU_GET(n->vals, struct nirt_core_output_record);

    VSETALL(n->vals->orig, 0.0);
    n->vals->h = 0.0;
    n->vals->v = 0.0;
    n->vals->d_orig = 0.0;
    n->vals->seg = NULL;

    _nirt_core_diff_create(ns);

    /* Populate the output key and type information */
    {
	std::string s(nirt_cmd_tbl_defs);
	std::string entry, key;
	std::stringstream ss(s);
	int place = 0;
	while (std::getline(ss, entry, ',')) {
	    std::string tentry;
	    size_t sb = entry.find_first_not_of(" \t");
	    size_t se = entry.find_last_not_of(" \t");
	    if (sb != std::string::npos && se != std::string::npos) {
		tentry = entry.substr(sb, se - sb + 1);
	    }
	    if (!place) { key = tentry; place++; continue; }
	    if (place == 1) {
		bu_avs_add(n->val_types, key.c_str(), tentry.c_str());
		place++;
		continue;
	    }
	    if (place == 2) {
		if (!tentry.empty()) {
		    bu_avs_add(n->val_docs, key.c_str(), tentry.c_str());
		}
		place = 0;
	    }
	}
    }

    n->u_data = NULL;

    /* Initial direction is -x */
    VSET(n->vals->dir, -1, 0, 0);

    /* Set up the default NIRT formatting output */
    std::ifstream fs;
    std::string fmtline;

    char default_fmt[MAXPATHLEN] = {0};
    bu_dir(default_fmt, MAXPATHLEN, BU_DIR_DATA, "nirt/default.nrt", NULL);
    fs.open(default_fmt, std::fstream::binary);
    if (!fs.is_open()) {
	bu_log("Error - could not load default NIRT formatting file: %s\n", default_fmt);
	return -1;
    }
    while (std::getline(fs, fmtline)) {
	if (nirt_core_exec(ns, fmtline.c_str()) < 0) {
	    bu_log("Error - could not load default NIRT formatting file: %s\n", default_fmt);
	    return -1;
	}
    }

    fs.close();

    return 0;
}

extern "C" int
nirt_core_init_dbip(struct nirt_core_state *ns, struct db_i *dbip)
{
    if (!ns || !ns->i || !dbip || ns->i->dbip != DBI_NULL) return -1;

    RT_CK_DBI(dbip);

    ns->i->dbip = db_clone_dbi(dbip, NULL);
    if (ns->i->dbip == DBI_NULL) return -1;

    /* initialize the application structure */
    RT_APPLICATION_INIT(ns->i->ap);
    ns->i->ap->a_hit = _nirt_core_if_hit;        /* branch to if_hit routine */
    ns->i->ap->a_miss = _nirt_core_if_miss;      /* branch to if_miss routine */
    ns->i->ap->a_overlap = _nirt_core_if_overlap;/* branch to if_overlap routine */
    ns->i->ap->a_logoverlap = rt_silent_logoverlap;
    ns->i->ap->a_onehit = 0;               /* continue through shotline after hit */
    ns->i->ap->a_purpose = "NIRT ray";
    ns->i->ap->a_rt_i = _nirt_core_get_rtip(ns);         /* rt_i pointer */
    ns->i->ap->a_resource = _nirt_core_get_resource(ns); /* note: resource is initialized by get_rtip */
    ns->i->ap->a_zero1 = 0;           /* sanity check, sayth raytrace.h */
    ns->i->ap->a_zero2 = 0;           /* sanity check, sayth raytrace.h */
    ns->i->ap->a_uptr = (void *)ns;

    /* If we've already got something, go ahead and prep */
    if (ns->i->need_reprep && ns->i->active_paths.size() > 0) {
	if (_nirt_core_raytrace_prep(ns)) {
	    nirt_core_err(ns, "Error - raytrace prep failed during initialization!\n");
	    return -1;
	}
    }

    /* By default use the .g units */
    ns->i->base2local = dbip->dbi_base2local;
    ns->i->local2base = dbip->dbi_local2base;
    return 0;
}


extern "C" int
nirt_core_clear_dbip(struct nirt_core_state *ns)
{
    if (!ns || !ns->i) return -1;

    if (ns->i->dbip != DBI_NULL) {
	db_close(ns->i->dbip);
	ns->i->dbip = DBI_NULL;
    }

    /* clear relevant parts of the application structure */
    if (ns->i->rtip) rt_clean(ns->i->rtip);
    if (ns->i->rtip_air) rt_clean(ns->i->rtip_air);
    ns->i->ap->a_rt_i = NULL;
    ns->i->ap->a_resource = NULL;

    ns->i->active_paths.clear();

    ns->i->base2local = 0.0;
    ns->i->local2base = 0.0;
    return 0;
}

void
nirt_core_destroy_contents(struct nirt_core_state *ns)
{
    if (!ns || !ns->i) return;
    bu_vls_free(&ns->nirt_cmd);
    bu_vls_free(&ns->nirt_format_file);
    bu_vls_free(&ns->plotfile);
    bu_vls_free(ns->i->err);
    bu_vls_free(ns->i->msg);
    bu_vls_free(ns->i->out);
    bv_vlist_cleanup(&(ns->i->s_vlist));
    bv_vlblock_free(ns->i->segs);

    _nirt_core_diff_destroy(ns);

    if (ns->i->rtip != RTI_NULL) rt_i_destroy(ns->i->rtip);
    if (ns->i->rtip_air != RTI_NULL) rt_i_destroy(ns->i->rtip_air);

    if (ns->i->dbip != DBI_NULL) db_close(ns->i->dbip);

    BU_PUT(ns->i->vals, struct nirt_core_output_record);

    bu_avs_free(ns->i->val_types);
    bu_avs_free(ns->i->val_docs);
    BU_PUT(ns->i->val_types, struct bu_attribute_value_set);
    BU_PUT(ns->i->val_docs, struct bu_attribute_value_set);

    BU_PUT(ns->i->res, struct resource);
    BU_PUT(ns->i->res_air, struct resource);
    BU_PUT(ns->i->err, struct bu_vls);
    BU_PUT(ns->i->msg, struct bu_vls);
    BU_PUT(ns->i->out, struct bu_vls);
    BU_PUT(ns->i->ap, struct application);
    delete ns->i;
    ns->i = NULL;
}

/* Note - defined inside the execute-once do-while loop to allow for putting a
 * semicolon at the end of a NIRT_HOOK() statement (makes code formatters
 * happier) */
#define NIRT_HOOK(btype,htype) \
    do { if (ns->i->btype && ns->i->htype){(*ns->i->htype)(ns, ns->i->u_data);} } \
    while (0)

int
nirt_core_exec(struct nirt_core_state *ns, const char *script)
{
    ns->i->ret = 0;
    ns->i->b_state = false;
    ns->i->b_segs = false;
    ns->i->b_objs = false;
    ns->i->b_frmts = false;
    ns->i->b_view = false;

    /* Unless told otherwise, clear the textual outputs
     * before each nirt_core_exec call. */
    if (!ns->i->out_accumulate) bu_vls_trunc(ns->i->out, 0);
    if (!ns->i->err_accumulate) bu_vls_trunc(ns->i->err, 0);

    if (script) {
	ns->i->ret = _nirt_core_parse_script(ns, script);
    } else {
	return 0;
    }

    NIRT_HOOK(b_state, h_state);
    NIRT_HOOK(b_segs, h_segs);
    NIRT_HOOK(b_objs, h_objs);
    NIRT_HOOK(b_frmts, h_frmts);
    NIRT_HOOK(b_view, h_view);

    return ns->i->ret;
}

void *
nirt_core_udata(struct nirt_core_state *ns, void *u_data)
{
    if (!ns) return NULL;
    if (u_data) ns->i->u_data = u_data;
    return ns->i->u_data;
}

void
nirt_core_hook(struct nirt_core_state *ns, nirt_core_hook_t hf, int flag)
{
    if (!ns || !hf) return;
    switch (flag) {
	case NIRT_CORE_ALL:
	    ns->i->h_state = hf;
	    break;
	case NIRT_CORE_OUT:
	    ns->i->h_out = hf;
	    break;
	case NIRT_CORE_MSG:
	    ns->i->h_msg = hf;
	    break;
	case NIRT_CORE_ERR:
	    ns->i->h_err = hf;
	    break;
	case NIRT_CORE_SEGS:
	    ns->i->h_segs = hf;
	    break;
	case NIRT_CORE_OBJS:
	    ns->i->h_objs = hf;
	    break;
	case NIRT_CORE_FRMTS:
	    ns->i->h_frmts = hf;
	    break;
	case NIRT_CORE_VIEW:
	    ns->i->h_view = hf;
	    break;
	default:
	    bu_log("Error: unknown hook type %d\n", flag);
	    return;
    }
}

#define NCFC(nf) ((flags & nf) && !all_set) || (all_set &&  !((flags & nf)))

void
nirt_core_clear(struct nirt_core_state *ns, int flags)
{
    int all_set;
    if (!ns) return;
    all_set = (flags & NIRT_CORE_ALL) ? 1 : 0;

    if (NCFC(NIRT_CORE_OUT)) {
	bu_vls_trunc(ns->i->out, 0);
    }

    if (NCFC(NIRT_CORE_ERR)) {
	bu_vls_trunc(ns->i->err, 0);
    }

    if (NCFC(NIRT_CORE_SEGS)) {
	for (size_t i = 0; i < ns->i->segs->nused; ++i)
	    BV_FREE_VLIST(ns->i->segs->free_vlist_hd, &ns->i->segs->head[i]);
    }

    if (NCFC(NIRT_CORE_OBJS)) {
    }

    if (NCFC(NIRT_CORE_FRMTS)) {
    }

    if (NCFC(NIRT_CORE_VIEW)) {
    }

    /* Standard outputs handled - now, if NIRT_CORE_ALL was
     * supplied, clear any internal state. */
    if (flags == NIRT_CORE_ALL) {
    }

}

void
nirt_core_log(struct bu_vls *o, struct nirt_core_state *ns, int output_type)
{
    if (!o || !ns) return;
    switch (output_type) {
	case NIRT_CORE_ALL:
	    bu_vls_sprintf(o, "%s", "NIRT_CORE_ALL: TODO\n");
	    break;
	case NIRT_CORE_OUT:
	    bu_vls_strcpy(o, bu_vls_cstr(ns->i->out));
	    break;
	case NIRT_CORE_MSG:
	    bu_vls_strcpy(o, bu_vls_cstr(ns->i->msg));
	    break;
	case NIRT_CORE_ERR:
	    bu_vls_strcpy(o, bu_vls_cstr(ns->i->err));
	    break;
	case NIRT_CORE_SEGS:
	    bu_vls_sprintf(o, "%s", "NIRT_CORE_SEGS: TODO\n");
	    break;
	case NIRT_CORE_OBJS:
	    bu_vls_sprintf(o, "%s", "NIRT_CORE_OBJS: TODO\n");
	    break;
	case NIRT_CORE_FRMTS:
	    bu_vls_sprintf(o, "%s", "NIRT_CORE_FRMTS: TODO\n");
	    break;
	case NIRT_CORE_VIEW:
	    bu_vls_sprintf(o, "%s", "NIRT_CORE_VIEW: TODO\n");
	    break;
	default:
	    bu_log("Error: unknown output type %d\n", output_type);
	    return;
    }

}

int
nirt_core_help(struct bu_vls *h, struct nirt_core_state *ns,  bu_opt_format_t UNUSED(output_type))
{
    if (!h || !ns) return -1;
    return 0;
}


struct nirt_core_state *
nirt_core_create(void)
{
    struct nirt_core_state *state;

    BU_GET(state, struct nirt_core_state);
    if (nirt_core_init(state) < 0) {
	nirt_core_destroy_contents(state);
	BU_PUT(state, struct nirt_core_state);
	return NULL;
    }
    return state;
}


int
nirt_core_configure(struct nirt_core_state *state, const char *command,
	const char *format_file, const char *plot_file,
	const struct bu_color *odd, const struct bu_color *even,
	const struct bu_color *gap, const struct bu_color *overlap)
{
    if (!state || !command || !format_file || !plot_file || !odd || !even ||
	    !gap || !overlap)
	return -1;

    bu_vls_sprintf(&state->nirt_cmd, "# %s", command);
    bu_vls_sprintf(&state->nirt_format_file, "%s", format_file);
    bu_vls_sprintf(&state->plotfile, "%s", plot_file);
    BU_COLOR_CPY(&state->color_odd, odd);
    BU_COLOR_CPY(&state->color_even, even);
    BU_COLOR_CPY(&state->color_gap, gap);
    BU_COLOR_CPY(&state->color_ovlp, overlap);
    return 0;
}


int
nirt_core_set_objects(struct nirt_core_state *state, int argc,
	const char *argv[])
{
    if (!state || argc < 0 || (argc && !argv))
	return -1;

    std::vector<std::string> objects;
    objects.reserve((size_t)argc);
    for (int i = 0; i < argc; i++) {
	if (!argv[i])
	    return -1;
	if (std::find(objects.begin(), objects.end(), argv[i]) == objects.end())
	    objects.push_back(argv[i]);
    }

    if (state->i->active_paths.size() == objects.size() &&
	    std::is_permutation(state->i->active_paths.begin(),
		state->i->active_paths.end(), objects.begin()))
	return 0;

    state->i->active_paths.swap(objects);
    state->i->need_reprep = 1;
    return 0;
}


void
nirt_core_destroy(struct nirt_core_state *state)
{
    if (!state) return;
    nirt_core_destroy_contents(state);
    BU_PUT(state, struct nirt_core_state);
}




// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
