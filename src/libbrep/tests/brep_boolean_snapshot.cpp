/*          B R E P _ B O O L E A N _ S N A P S H O T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
/** @file brep_boolean_snapshot.cpp
 * Check a native Boolean stage against its provenance companion.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "bu/app.h"
#include "bu/log.h"
#include "brep.h"

namespace {

using Row = std::map<std::string, std::string>;

std::vector<std::string>
fields(const std::string &line)
{
    std::istringstream input(line);
    std::vector<std::string> result;
    std::string value;
    while (std::getline(input, value, ',')) {
	if (!value.empty() && value.back() == '\r')
	    value.pop_back();
	result.push_back(value);
    }
    return result;
}

int
integer(const Row &row, const std::string &name)
{
    const auto &text = row.at(name);
    size_t end = 0;
    const int value = std::stoi(text, &end);
    if (end != text.size())
	throw std::runtime_error("Invalid integer in " + name);
    return value;
}

double
number(const Row &row, const std::string &name)
{
    std::istringstream input(row.at(name));
    input.imbue(std::locale::classic());
    double value;
    if (!(input >> value) || !std::isfinite(value))
	throw std::runtime_error("Invalid number in " + name);
    input >> std::ws;
    if (!input.eof())
	throw std::runtime_error("Trailing data in " + name);
    return value;
}

void
check_point(const Row &row, const std::string &prefix, int end, const ON_3dPoint &point)
{
    const std::string suffix = std::to_string(end);
    const ON_3dPoint recorded(number(row, prefix + "x" + suffix),
	number(row, prefix + "y" + suffix), number(row, prefix + "z" + suffix));
    // Re-evaluation after reading the archive may round independently.
    constexpr double ROUNDTRIP_ULPS = 64.0;
    const double scale = std::max({1.0, std::fabs(point.x), std::fabs(point.y), std::fabs(point.z)});
    if (!point.IsValid() || recorded.DistanceTo(point) > ROUNDTRIP_ULPS * ON_EPSILON * scale)
	throw std::runtime_error("Snapshot position differs at " + prefix + suffix);
}

void
check_snapshot(const char *geometry_path, const char *provenance_path)
{
    std::ifstream geometry(geometry_path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(geometry)), std::istreambuf_iterator<char>());
    if (!geometry || bytes.empty())
	throw std::runtime_error("Cannot read snapshot geometry");
    ON_Read3dmBufferArchive archive(bytes.size(), bytes.data(), false,
	ON_BinaryArchive::CurrentArchiveVersion(), ON::Version());
    ON_Brep brep;
    if (!brep.Read(archive))
	throw std::runtime_error("Cannot decode snapshot geometry");

    std::ifstream provenance(provenance_path);
    std::string line;
    if (!std::getline(provenance, line))
	throw std::runtime_error("Cannot read snapshot provenance");
    const auto columns = fields(line);
    std::vector<bool> recorded(brep.m_T.Count(), false);
    while (std::getline(provenance, line)) {
	const auto values = fields(line);
	if (values.size() != columns.size())
	    throw std::runtime_error("Incomplete snapshot provenance row");
	Row row;
	for (size_t i = 0; i < columns.size(); ++i)
	    row.emplace(columns[i], values[i]);
	const int index = integer(row, "trim");
	if (index < 0 || index >= brep.m_T.Count() || recorded[index])
	    throw std::runtime_error("Invalid or repeated trim index");
	const auto &trim = brep.m_T[index];
	const auto *edge = trim.Edge();
	const auto *face = trim.Face();
	if (!edge || !face || !face->SurfaceOf() ||
	    integer(row, "edge") != edge->m_edge_index ||
	    integer(row, "uses") != edge->TrimCount() ||
	    integer(row, "face") != face->m_face_index ||
	    integer(row, "loop") != trim.m_li ||
	    integer(row, "reverse_trim") != trim.m_bRev3d ||
	    integer(row, "reverse_face") != face->m_bRev)
	    throw std::runtime_error("Snapshot topology differs from provenance");
	for (int end : {0, 1}) {
	    const auto uv = trim.PointAt(trim.Domain()[end != trim.m_bRev3d]);
	    check_point(row, "", end, edge->PointAt(edge->Domain()[end]));
	    check_point(row, "t", end, face->SurfaceOf()->PointAt(uv.x, uv.y));
	    if (integer(row, "v" + std::to_string(end)) != edge->m_vi[end])
		throw std::runtime_error("Snapshot vertex index differs");
	    if (edge->Vertex(end))
		check_point(row, "v", end, edge->Vertex(end)->Point());
	    (void)integer(row, "vertex_key" + std::to_string(end));
	}
	for (const auto *key : {"source", "support_key", "origin_key", "input_edge", "edge_key"})
	    (void)integer(row, key);
	for (const auto *span : {"span0", "span1", "input_span0", "input_span1"})
	    (void)number(row, span);
	recorded[index] = true;
    }
    if (!provenance.eof())
	throw std::runtime_error("Error reading snapshot provenance");
    for (int i = 0; i < brep.m_T.Count(); ++i)
	if (brep.m_T[i].m_trim_index >= 0 && brep.m_T[i].m_ei >= 0 && !recorded[i])
	    throw std::runtime_error("Snapshot trim has no provenance record");
}

}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc != 3) {
	bu_log("Usage: %s stage.brep stage.brep.csv\n", argv[0]);
	return 1;
    }
    try {
	check_snapshot(argv[1], argv[2]);
    } catch (const std::exception &error) {
	bu_log("Snapshot %s: %s\n", argv[1], error.what());
	return 1;
    }
    return 0;
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C++
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
