/*                G Q A _ P E R F O R M A N C E . C P P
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

#include "common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "bu/app.h"
#include "bu/datetime.h"
#include "bu/file.h"
#include "bu/log.h"
#include "bu/process.h"
#include "bu/str.h"
#include "bu/vls.h"
#include "../../src/libbu/json.hpp"

using json = nlohmann::json;

static const double PI = 3.14159265358979323846;

struct RunResult {
    std::string output;
    double seconds = 0.0;
};

struct Fixture {
    std::string label;
    std::string database;
    std::string object;
    json truth;
};

class ProcessCleanup {
public:
    explicit ProcessCleanup(struct bu_process **process) : m_process(process) {}
    ~ProcessCleanup()
    {
	if (*m_process) (void)bu_process_wait_n(m_process, 0);
    }

private:
    struct bu_process **m_process;
};

class TemporaryFiles {
public:
    void add(const std::string &path)
    {
	m_paths.push_back(path);
    }

    ~TemporaryFiles()
    {
	for (const std::string &path : m_paths)
	    (void)bu_file_delete(path.c_str());
    }

private:
    std::vector<std::string> m_paths;
};

static RunResult
run_process(const std::vector<std::string> &arguments,
    const std::string &input = std::string())
{
    std::vector<const char *> argv;
    for (const std::string &argument : arguments)
	argv.push_back(argument.c_str());
    argv.push_back(NULL);

    struct bu_process *process = NULL;
    const int64_t start = bu_gettime();
    bu_process_create(&process, argv.data(),
	BU_PROCESS_OUT_EQ_ERR | BU_PROCESS_HIDE_WINDOW);
    if (!process)
	throw std::runtime_error("unable to start " + arguments.front());
    ProcessCleanup cleanup(&process);
    if (!input.empty()) {
	FILE *stream = bu_process_file_open(process, BU_PROCESS_STDIN);
	if (!stream || fwrite(input.data(), 1, input.size(), stream) != input.size())
	    throw std::runtime_error("unable to write subprocess input");
	bu_process_file_close(process, BU_PROCESS_STDIN);
    }

    std::string output;
    char buffer[4096];
    int count = 0;
    while ((count = bu_process_read_n(process, BU_PROCESS_STDOUT,
	    sizeof(buffer), buffer)) > 0)
	output.append(buffer, count);
    const int status = bu_process_wait_n(&process, 0);
    const double seconds = (double)(bu_gettime() - start) / 1000000.0;
    if (status)
	throw std::runtime_error(arguments.front() + " failed:\n" + output);
    return {output, seconds};
}

static std::string
read_file(const std::string &path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("cannot read " + path);
    return std::string(std::istreambuf_iterator<char>(stream),
	std::istreambuf_iterator<char>());
}

static std::string
regex_literal(const std::string &text)
{
    std::string escaped;
    for (const char character : text) {
	if (std::string("\\^$.|?*+()[]{}").find(character) != std::string::npos)
	    escaped.push_back('\\');
	escaped.push_back(character);
    }
    return escaped;
}

static void
write_file(const std::string &path, const std::string &contents)
{
    std::ofstream stream(path, std::ios::binary);
    if (!stream || !(stream << contents))
	throw std::runtime_error("cannot write " + path);
}

static std::vector<double>
parse_doubles(const std::string &text)
{
    std::vector<double> values;
    std::stringstream stream(text);
    std::string value;
    while (std::getline(stream, value, ','))
	values.push_back(std::stod(value));
    return values;
}

static std::vector<size_t>
parse_sizes(const std::string &text)
{
    std::vector<size_t> values;
    std::stringstream stream(text);
    std::string value;
    while (std::getline(stream, value, ','))
	values.push_back((size_t)std::stoull(value));
    return values;
}

static json
legacy_values(const std::string &output, const std::string &object,
    bool volume_only)
{
    const std::string number = "([-+0-9.eE]+)";
    const std::string object_pattern = regex_literal(object);
    std::smatch match;
    json values;
    if (!std::regex_search(output, match,
	    std::regex("Volume:[\\s\\S]*?" + object_pattern + "\\s+" + number)))
	throw std::runtime_error("cannot parse legacy volume");
    values["volume_mm3"] = std::stod(match[1].str());
    if (volume_only) return values;
    if (!std::regex_search(output, match,
	    std::regex("Weight:[\\s\\S]*?" + object_pattern + "\\s+" + number)))
	throw std::runtime_error("cannot parse legacy weight");
    values["mass_g"] = std::stod(match[1].str());
    if (!std::regex_search(output, match, std::regex(object_pattern +
	    "\\s+[-+0-9.eE]+[^\\n]*\\n\\s*centroid:\\s*\\(" +
	    number + "\\s+" + number + "\\s+" + number + "\\)")))
	throw std::runtime_error("cannot parse legacy centroid");
    values["centroid_mm"] = {std::stod(match[1].str()),
	std::stod(match[2].str()), std::stod(match[3].str())};
    return values;
}

static double
distance(const json &left, const json &right)
{
    double squared = 0.0;
    for (size_t i = 0; i < 3; i++) {
	const double delta = left[i].get<double>() - right[i].get<double>();
	squared += delta * delta;
    }
    return sqrt(squared);
}

static json
measurement_errors(const json &values, const json &truth)
{
    json result = {
	{"volume_relative", fabs(values["volume_mm3"].get<double>() -
	    truth["volume_mm3"].get<double>()) / truth["volume_mm3"].get<double>()}
    };
    if (values.contains("mass_g"))
	result["mass_relative"] = fabs(values["mass_g"].get<double>() -
	    truth["mass_g"].get<double>()) / truth["mass_g"].get<double>();
    if (values.contains("centroid_mm"))
	result["centroid_mm"] = distance(values["centroid_mm"], truth["centroid_mm"]);
    if (values.contains("volume_centroid_mm"))
	result["volume_centroid_mm"] = distance(
	    values["volume_centroid_mm"], truth["volume_centroid_mm"]);
    if (values.contains("area_mm2"))
	result["area_relative"] = fabs(values["area_mm2"].get<double>() -
	    truth["area_mm2"].get<double>()) / truth["area_mm2"].get<double>();
    if (values.contains("inertia_tensor_g_mm2") &&
	!values["inertia_tensor_g_mm2"].is_null()) {
	double difference = 0.0;
	double scale = 0.0;
	for (size_t row = 0; row < 3; row++) {
	    for (size_t column = 0; column < 3; column++) {
		const double expected = truth["inertia_tensor_g_mm2"][row][column];
		const double delta = values["inertia_tensor_g_mm2"][row][column].get<double>() - expected;
		difference += delta * delta;
		scale += expected * expected;
	    }
	}
	result["inertia_frobenius_relative"] = sqrt(difference / scale);
    }
    return result;
}

static double
median(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    return values.size() % 2 ? values[middle] :
	0.5 * (values[middle - 1] + values[middle]);
}

static void
append_median_vector(json &summary, const std::vector<const json *> &rows,
    const std::string &metric)
{
    json vector = json::array();
    for (size_t coordinate = 0; coordinate < 3; coordinate++) {
	std::vector<double> observations;
	for (const json *row : rows) {
	    if ((*row)["values"].contains(metric) &&
		!(*row)["values"][metric].is_null())
		observations.push_back((*row)["values"][metric][coordinate]);
	}
	if (!observations.empty()) vector.push_back(median(observations));
    }
    if (vector.size() == 3) {
	const std::string key = metric == "centroid_mm" ?
	    "median_centroid_vector_mm" :
	    "median_volume_centroid_vector_mm";
	summary[key] = vector;
    }
}

static json
summarize(const json &rows, bool by_fixture)
{
    std::map<std::tuple<std::string, std::string, double>,
	std::vector<const json *>> groups;
    for (const json &row : rows) {
	const std::string fixture = by_fixture ? row["fixture"].get<std::string>() : "";
	groups[{fixture, row["method"].get<std::string>(),
	    row["work"].get<double>()}].push_back(&row);
    }
    json summaries = json::array();
    for (const auto &group : groups) {
	json summary = {{"method", std::get<1>(group.first)},
	    {"work", std::get<2>(group.first)},
	    {"runs", group.second.size()}};
	if (by_fixture) summary["fixture"] = std::get<0>(group.first);
	for (const std::string &metric : {"seconds", "volume_relative",
		"mass_relative", "centroid_mm", "volume_centroid_mm",
		"area_relative",
		"inertia_frobenius_relative"}) {
	    std::vector<double> observations;
	    for (const json *row : group.second) {
		if (metric != "seconds" && !row->contains("errors")) continue;
		const json &source = metric == "seconds" ? *row : (*row)["errors"];
		if (source.contains(metric)) observations.push_back(source[metric]);
	    }
	    if (!observations.empty()) summary["median_" + metric] = median(observations);
	}
	if (by_fixture) {
	    for (const std::string &metric : {"volume_mm3", "mass_g", "area_mm2"}) {
		std::vector<double> observations;
		for (const json *row : group.second) {
		    if ((*row)["values"].contains(metric) && !(*row)["values"][metric].is_null())
			observations.push_back((*row)["values"][metric]);
		}
		if (!observations.empty()) summary["median_" + metric] = median(observations);
	    }
	    append_median_vector(summary, group.second, "centroid_mm");
	    append_median_vector(summary, group.second, "volume_centroid_mm");
	}
	summaries.push_back(summary);
    }
    return summaries;
}

int
main(int argc, char **argv)
{
    bu_setprogname(argv[0]);
    if (argc < 3) {
	bu_log("Usage: %s gqa mged [--qmc] [--repetitions N] [--spacings CSV] "
	    "[--rays CSV] [--output FILE] [--model DATABASE OBJECT] "
	    "[--density FILE] [--volume-only] [--extreme-rotated-grid]\n", argv[0]);
	return 1;
    }
    try {
	const std::string gqa = argv[1];
	const std::string mged = argv[2];
	bool qmc = false;
	bool extreme_rotated = false;
	bool volume_only = false;
	size_t repetitions = 3;
	std::vector<double> spacings = {50.0, 25.0, 12.5};
	std::vector<size_t> ray_counts = {4096, 16384, 65536};
	std::vector<std::array<std::string, 2>> external_models;
	std::string density_path;
	std::string output_path = "gqa-performance.json";
	for (int i = 3; i < argc; i++) {
	    const std::string option = argv[i];
	    if (option == "--qmc") qmc = true;
	    else if (option == "--extreme-rotated-grid") extreme_rotated = true;
	    else if (option == "--volume-only") volume_only = true;
	    else if (option == "--model") {
		if (i + 2 >= argc) throw std::runtime_error("--model needs DATABASE and OBJECT");
		external_models.push_back({argv[++i], argv[++i]});
	    }
	    else if (i + 1 >= argc) throw std::runtime_error("missing option value");
	    else if (option == "--repetitions") repetitions = (size_t)std::stoull(argv[++i]);
	    else if (option == "--spacings") spacings = parse_doubles(argv[++i]);
	    else if (option == "--rays") ray_counts = parse_sizes(argv[++i]);
	    else if (option == "--density") density_path = argv[++i];
	    else if (option == "--output") output_path = argv[++i];
	    else throw std::runtime_error("unknown option " + option);
	}
	if (!repetitions || spacings.empty() || ray_counts.empty())
	    throw std::runtime_error("work levels and repetitions must be positive");

	char database[MAXPATHLEN] = {0};
	char density[MAXPATHLEN] = {0};
	char report[MAXPATHLEN] = {0};
	snprintf(database, sizeof(database), "gqa-performance-%d.g", bu_pid());
	snprintf(density, sizeof(density), "gqa-performance-%d-density.txt", bu_pid());
	snprintf(report, sizeof(report), "gqa-performance-%d-report.json", bu_pid());
	TemporaryFiles temporary_files;
	temporary_files.add(database);
	temporary_files.add(density);
	temporary_files.add(report);
	write_file(density, "5 1 solid\n");
	if (density_path.empty() && external_models.empty()) density_path = density;
	const double sine = 0.5;
	const double cosine = sqrt(3.0) / 2.0;
	std::ostringstream points;
	for (double z : {-150.0, 150.0}) {
	    for (const auto &xy : std::array<std::array<double, 2>, 4>{{
		{{-50, -100}}, {{50, -100}}, {{50, 100}}, {{-50, 100}}}})
		points << 100 + cosine*xy[0] - sine*xy[1] << ' '
		       << 200 + sine*xy[0] + cosine*xy[1] << ' ' << 300 + z << ' ';
	}
	const std::string script = "units mm\nin sphere.s sph 120 -40 30 100\n"
	    "in outer.s sph 120 -40 30 100\nin inner.s sph 120 -40 30 50\n"
	    "in rotated.s arb8 " + points.str() + "\nin long.s rpp 0 1000000 0 1 0 1\n"
	    "r sphere.r u sphere.s\nr shell.r u outer.s - inner.s\n"
	    "r rotated.r u rotated.s\nr long.r u long.s\n"
	    "adjust sphere.r GIFTmater 5\nadjust shell.r GIFTmater 5\n"
	    "adjust rotated.r GIFTmater 5\nadjust long.r GIFTmater 5\nq\n";
	run_process({mged, "-c", database}, script);

	const double sphere_volume = 4.0 * PI * 100.0*100.0*100.0 / 3.0;
	const double sphere_mass = sphere_volume / 1000.0;
	const double sphere_inertia = 0.4 * sphere_mass * 100.0*100.0;
	const double shell_volume = 7.0 * sphere_volume / 8.0;
	const double shell_mass = shell_volume / 1000.0;
	const double shell_inertia = 0.4 * shell_mass *
	    (pow(100.0, 5) - pow(50.0, 5)) / (pow(100.0, 3) - pow(50.0, 3));
	const double xy_inertia = sine * cosine * 15000000.0;
	std::map<std::string, json> analytic_truth = {
	    {"sphere.r", {{"volume_mm3", sphere_volume}, {"mass_g", sphere_mass},
		{"area_mm2", 4*PI*100*100}, {"centroid_mm", {120, -40, 30}},
		{"volume_centroid_mm", {120, -40, 30}},
		{"inertia_tensor_g_mm2", {{sphere_inertia, 0, 0}, {0, sphere_inertia, 0}, {0, 0, sphere_inertia}}}}},
	    {"shell.r", {{"volume_mm3", shell_volume}, {"mass_g", shell_mass},
		{"area_mm2", 4*PI*(100*100 + 50*50)}, {"centroid_mm", {120, -40, 30}},
		{"volume_centroid_mm", {120, -40, 30}},
		{"inertia_tensor_g_mm2", {{shell_inertia, 0, 0}, {0, shell_inertia, 0}, {0, 0, shell_inertia}}}}},
	    {"rotated.r", {{"volume_mm3", 6000000}, {"mass_g", 6000}, {"area_mm2", 220000},
		{"centroid_mm", {100, 200, 300}},
		{"volume_centroid_mm", {100, 200, 300}}, {"inertia_tensor_g_mm2",
		{{61250000, xy_inertia, 0}, {xy_inertia, 53750000, 0}, {0, 0, 25000000}}}}},
	    {"long.r", {{"volume_mm3", 1000000}, {"mass_g", 1000}, {"area_mm2", 4000002},
		{"centroid_mm", {500000, 0.5, 0.5}},
		{"volume_centroid_mm", {500000, 0.5, 0.5}}, {"inertia_tensor_g_mm2",
		{{1000.0/6.0, 0, 0}, {0, 1000.0*(1000000.0*1000000.0 + 1)/12, 0},
		 {0, 0, 1000.0*(1000000.0*1000000.0 + 1)/12}}}}}
	};
	std::vector<Fixture> fixtures;
	if (external_models.empty()) {
	    for (const auto &entry : analytic_truth)
		fixtures.push_back({entry.first, database, entry.first, entry.second});
	} else {
	    for (const auto &model : external_models)
		fixtures.push_back({model[0] + ":" + model[1], model[0], model[1], json()});
	}

	json rows = json::array();
	for (size_t repetition = 0; repetition < repetitions; repetition++) {
	    for (const auto &fixture : fixtures) {
		for (double spacing : spacings) {
		    const std::string work = std::to_string(spacing);
		    bu_log("legacy-grid %s spacing=%g\n", fixture.label.c_str(), spacing);
		    std::vector<std::string> arguments = {gqa,
			volume_only ? "-Av" : "-Avwc", "-g", work + "," + work};
		    if (!volume_only && !density_path.empty()) {
			arguments.push_back("-f");
			arguments.push_back(density_path);
		    }
		    arguments.push_back(fixture.database);
		    arguments.push_back(fixture.object);
		    RunResult legacy = run_process(arguments);
		    json values = legacy_values(legacy.output, fixture.object, volume_only);
		    json row = {{"method", "legacy-grid"}, {"fixture", fixture.label},
			{"work", spacing}, {"repetition", repetition}, {"seconds", legacy.seconds},
			{"values", values}};
		    if (!fixture.truth.is_null())
			row["errors"] = measurement_errors(values, fixture.truth);
		    rows.push_back(row);
		    for (const std::string &sampler : {"grid", "grid-rotated"}) {
			if (fixture.object == "long.r" && sampler == "grid-rotated" && !extreme_rotated)
			    continue;
			bu_log("modern-%s %s spacing=%g\n", sampler.c_str(), fixture.label.c_str(), spacing);
			arguments = {gqa, "--analyze", "--measure",
			    volume_only ? "volume,area,volume-centroid" :
			    "volume,mass,area,centroid,volume-centroid,moments",
			    "--sampler", sampler, "--spacing", work, "--refine", "0"};
			if (!volume_only && !density_path.empty()) {
			    arguments.push_back("--density");
			    arguments.push_back(density_path);
			}
			arguments.insert(arguments.end(), {"--json", report,
			    fixture.database, fixture.object});
			RunResult modern = run_process(arguments);
			json result = json::parse(read_file(report));
			values = result["model"];
			row = {{"method", "modern-" + sampler}, {"fixture", fixture.label},
			    {"work", spacing}, {"repetition", repetition}, {"seconds", modern.seconds},
			    {"ray_count", result["ray_count"]}, {"values", values}};
			if (!fixture.truth.is_null())
			    row["errors"] = measurement_errors(values, fixture.truth);
			rows.push_back(row);
		    }
		}
		std::vector<std::string> sequences = {"random"};
		if (qmc) sequences.push_back("qmc");
		for (const std::string &sequence : sequences) {
		    for (size_t rays : ray_counts) {
			bu_log("crofton-%s %s rays=%zu\n", sequence.c_str(), fixture.label.c_str(), rays);
			std::vector<std::string> arguments = {gqa, "--analyze", "--measure",
			    volume_only ? "volume,area,volume-centroid" :
			    "volume,mass,area,centroid,volume-centroid,moments",
			    "--sampler", "crofton",
			    "--sequence", sequence, "--seed", std::to_string(repetition),
			    "--rays", std::to_string(rays), "--uncertainty"};
			if (!volume_only && !density_path.empty()) {
			    arguments.push_back("--density");
			    arguments.push_back(density_path);
			}
			arguments.insert(arguments.end(), {"--json", report,
			    fixture.database, fixture.object});
			RunResult crofton = run_process(arguments);
			json result = json::parse(read_file(report));
			json values = result["model"];
			json row = {{"method", "crofton-" + sequence}, {"fixture", fixture.label},
			    {"work", rays}, {"repetition", repetition}, {"seconds", crofton.seconds},
			    {"ray_count", result["ray_count"]}, {"values", values},
			    {"sampling_uncertainty", result["sampling_uncertainty"]}};
			if (!fixture.truth.is_null())
			    row["errors"] = measurement_errors(values, fixture.truth);
			rows.push_back(row);
		    }
		}
	    }
	}
	json result = {{"repetitions", repetitions}, {"spacings_mm", spacings},
	    {"ray_counts", ray_counts}, {"volume_only", volume_only},
	    {"rows", rows},
	    {"summary", summarize(rows, false)},
	    {"fixture_summary", summarize(rows, true)}};
	write_file(output_path, result.dump(2) + "\n");
	const json &console_summary = external_models.empty() ?
	    result["summary"] : result["fixture_summary"];
	for (const json &summary : console_summary) {
	    if (summary.contains("fixture"))
		bu_log("%s\n", summary["fixture"].get<std::string>().c_str());
	    bu_log("%-20s %10g %9.4fs",
		summary["method"].get<std::string>().c_str(), summary["work"].get<double>(),
		summary["median_seconds"].get<double>());
	    if (summary.contains("median_volume_relative")) {
		bu_log(" volume-error=%.3g",
		    summary["median_volume_relative"].get<double>());
		if (summary.contains("median_centroid_mm"))
		    bu_log(" centroid-error=%.3gmm",
			summary["median_centroid_mm"].get<double>());
	    }
	    else
		if (summary.contains("median_mass_g"))
		    bu_log(" volume=%.9g mass=%.9g",
			summary["median_volume_mm3"].get<double>(),
			summary["median_mass_g"].get<double>());
		else
		    bu_log(" volume=%.9g",
			summary["median_volume_mm3"].get<double>());
	    bu_log("\n");
	}
	bu_log("Wrote %s\n", output_path.c_str());
    } catch (const std::exception &error) {
	bu_log("gqa_performance: %s\n", error.what());
	return 1;
    }
    return 0;
}
