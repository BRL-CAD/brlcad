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
#include <utility>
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

std::vector<Row>
read_rows(const char *path)
{
    std::ifstream input(path);
    std::string line;
    if (!std::getline(input, line))
	throw std::runtime_error("Cannot read snapshot provenance");
    const auto columns = fields(line);
    std::vector<Row> rows;
    while (std::getline(input, line)) {
	const auto values = fields(line);
	if (values.size() != columns.size())
	    throw std::runtime_error("Incomplete snapshot provenance row");
	Row row;
	for (size_t i = 0; i < columns.size(); ++i)
	    if (!row.emplace(columns[i], values[i]).second)
		throw std::runtime_error("Repeated snapshot provenance column");
	rows.push_back(std::move(row));
    }
    if (!input.eof())
	throw std::runtime_error("Error reading snapshot provenance");
    return rows;
}

void
check_position(const ON_3dPoint &recorded, const ON_3dPoint &point)
{
    // Re-evaluation after reading the archive may round independently.
    constexpr double ROUNDTRIP_ULPS = 64.0;
    const double scale = std::max({1.0, std::fabs(point.x), std::fabs(point.y), std::fabs(point.z)});
    if (!point.IsValid() || recorded.DistanceTo(point) > ROUNDTRIP_ULPS * ON_EPSILON * scale)
	throw std::runtime_error("Snapshot position differs");
}

void
check_point(const Row &row, const std::string &prefix, int end, const ON_3dPoint &point)
{
    const std::string suffix = std::to_string(end);
    const ON_3dPoint recorded(number(row, prefix + "x" + suffix),
	number(row, prefix + "y" + suffix), number(row, prefix + "z" + suffix));
    check_position(recorded, point);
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

    const std::vector<std::string> fit_columns = {"edge_tolerance", "trim_tolerance_u",
	"trim_tolerance_v", "vertex_tolerance0", "vertex_tolerance1"};
    std::vector<bool> recorded(brep.m_T.Count(), false);
    for (const auto &row : read_rows(provenance_path)) {
	// Older companions retain positions and topology without declared
	// fits. Accept that schema, but never a partially recorded fit.
	size_t fit_fields = 0;
	for (const auto &column : fit_columns)
	    fit_fields += row.count(column);
	if (fit_fields && fit_fields != fit_columns.size())
	    throw std::runtime_error("Incomplete snapshot fit tolerances");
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
	    if (fit_fields && !EQUAL(number(row, "vertex_tolerance" + std::to_string(end)),
		    edge->Vertex(end) ? edge->Vertex(end)->m_tolerance : -1.0))
		throw std::runtime_error("Snapshot vertex tolerance differs");
	    (void)integer(row, "vertex_key" + std::to_string(end));
	}
	if (fit_fields && (!EQUAL(number(row, "edge_tolerance"), edge->m_tolerance) ||
	    !EQUAL(number(row, "trim_tolerance_u"), trim.m_tolerance[0]) ||
	    !EQUAL(number(row, "trim_tolerance_v"), trim.m_tolerance[1])))
	    throw std::runtime_error("Snapshot fit tolerance differs");
	for (const auto *key : {"source", "support_key", "origin_key", "input_edge", "edge_key"})
	    (void)integer(row, key);
	for (const auto *span : {"span0", "span1", "input_span0", "input_span1"})
	    (void)number(row, span);
	recorded[index] = true;
    }
    for (int i = 0; i < brep.m_T.Count(); ++i)
	if (brep.m_T[i].m_trim_index >= 0 && brep.m_T[i].m_ei >= 0 && !recorded[i])
	    throw std::runtime_error("Snapshot trim has no provenance record");
}

std::map<std::string, const ON_Curve *>
read_curve_snapshot(ONX_Model &model, const char *geometry_path)
{
    if (!model.Read(geometry_path))
	throw std::runtime_error("Cannot decode curve snapshot");
    std::map<std::string, const ON_Curve *> curves;
    ONX_ModelComponentIterator iterator(model, ON_ModelComponent::Type::ModelGeometry);
    for (auto *entry = iterator.FirstComponent(); entry; entry = iterator.NextComponent()) {
	const auto *component = ON_ModelGeometryComponent::Cast(entry);
	const auto *attributes = component ? component->Attributes(nullptr) : nullptr;
	const auto *geometry = component ? component->Geometry(nullptr) : nullptr;
	if (!attributes || !geometry || !geometry->IsValid())
	    throw std::runtime_error("Invalid curve snapshot object");
	ON_wString crc;
	if (!attributes->GetUserString(L"geometry_crc", crc) ||
	    ON_String(crc) != std::to_string(geometry->DataCRC(0)).c_str())
	    throw std::runtime_error("Curve snapshot geometry changed during serialization");
	const ON_String name(attributes->Name());
	if (ON_Surface::Cast(geometry)) {
	    if (name != "surface")
		throw std::runtime_error("Unknown curve snapshot surface");
	    continue;
	}
	const auto *curve = ON_Curve::Cast(geometry);
	if (!curve || !curves.emplace(name.Array(), curve).second)
	    throw std::runtime_error("Invalid or repeated curve snapshot curve");
    }
    if (curves.empty())
	throw std::runtime_error("Curve snapshot has no native curves");
    return curves;
}


void
check_loop_snapshot(const char *geometry_path, const char *provenance_path, int loop)
{
    ONX_Model model;
    auto curves = read_curve_snapshot(model, geometry_path);
    size_t recorded = 0;
    for (const auto &row : read_rows(provenance_path)) {
	if (integer(row, "loop") != loop || row.at("kind") != "input")
	    continue;
	const int side = integer(row, "side");
	if (side != 1 && side != 2)
	    throw std::runtime_error("Invalid loop snapshot side");
	const std::string name = std::string(side == 1 ? "first_" : "second_") +
	    std::to_string(integer(row, "curve"));
	const auto found = curves.find(name);
	if (found == curves.end())
	    throw std::runtime_error("Loop input has no native curve");
	const ON_Curve &curve = *found->second;
	if (!EQUAL(curve.Domain()[0], number(row, "t0")) ||
	    !EQUAL(curve.Domain()[1], number(row, "t1")))
	    throw std::runtime_error("Loop snapshot domain differs");
	for (int end : {0, 1}) {
	    const std::string suffix = std::to_string(end);
	    const ON_3dPoint recorded_point(number(row, "u" + suffix),
		number(row, "v" + suffix), 0.0);
	    check_position(recorded_point, curve.PointAt(curve.Domain()[end]));
	}
	curves.erase(found);
	++recorded;
    }
    if (recorded == 0 || !curves.empty())
	throw std::runtime_error("Loop snapshot has unrecorded native curves");
}

}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    const bool loop_snapshot = argc == 5 && std::string(argv[1]) == "--loop";
    const bool curve_snapshot = argc == 3 && std::string(argv[1]) == "--curves";
    if (argc != 3 && !loop_snapshot) {
	bu_log("Usage: %s stage.brep stage.brep.csv\n"
	    "       %s --loop loop.3dm trace.trims.csv loop_index\n"
	    "       %s --curves curves.3dm\n", argv[0], argv[0], argv[0]);
	return 1;
    }
    const char *geometry_path = argv[loop_snapshot || curve_snapshot ? 2 : 1];
    try {
	if (curve_snapshot) {
	    ONX_Model model;
	    (void)read_curve_snapshot(model, geometry_path);
	} else if (loop_snapshot) {
	    const Row index = {{"loop", argv[4]}};
	    check_loop_snapshot(argv[2], argv[3], integer(index, "loop"));
	} else {
	    check_snapshot(argv[1], argv[2]);
	}
    } catch (const std::exception &error) {
	bu_log("Snapshot %s: %s\n", geometry_path, error.what());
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
