/*                   B R E P _ L O F T . H
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */
#include "common.h"

#ifndef LIBGED_BOT_BREP_LOFT_H
#define LIBGED_BOT_BREP_LOFT_H
#include <map>
#include <memory>
#include <set>
#include <Eigen/LU>
#include "brep_fit.h"

namespace bot_loft {

using Edge = std::pair<int,int>;

// Both fitters use the same face ownership and crease classification.
struct Connectivity {
    const bot_shell &mesh;
    std::vector<ON_3dVector> normals;
    std::map<Edge,int> left;
    std::set<Edge> sharp;
    std::vector<std::vector<int>> incident;
    explicit Connectivity(const bot_shell &m) : mesh(m), incident(m.points.size()) {}
};

void trim_section_ends(std::vector<int> &run, const Connectivity &top);

struct Section {
    std::unique_ptr<ON_NurbsSurface> surface;
    bot_section_net nets;
    std::vector<std::pair<int,double>> rim[2];
    double bound = 0;

    bool fit(const Connectivity &top, std::vector<int> &group, double limit, double tol, bool reduce);
    double extension_gain(const Connectivity &top, const std::vector<int> &grown,
	    const std::vector<bool> &occupied, double tol) const;
    bool extend(const Connectivity &top, const std::vector<int> &ring, const std::vector<bool> &occupied,
	    const std::vector<bool> &used, std::vector<int> &grown, double limit, double tol, bool reduce);
};

constexpr int degree = 3;
constexpr int arc_degree = 2*degree;
using Net = Eigen::MatrixXd;
using Column = Eigen::VectorXd;

struct Basis {
    int first;
    double w[degree+1];

    Basis(double u, int n)
    {
	first = std::clamp(int(u*n),0,n-1);
	double t = u*n-first, s = 1-t;
	w[0] = s*s*s/6;
	w[1] = (4-6*t*t+3*t*t*t)/6;
	w[2] = (4-6*s*s+3*s*s*s)/6;
	w[3] = t*t*t/6;
    }
};

inline Net
bernstein_inverse()
{
    Net m(arc_degree+1,arc_degree+1);
    for (int i = 0; i <= arc_degree; ++i) {
	double t = double(i)/arc_degree;
	double binomial = 1;
	for (int j = 0; j <= arc_degree; ++j) {
	    m(i,j) = binomial*std::pow(t,j)*std::pow(1-t,arc_degree-j);
	    binomial *= double(arc_degree-j)/(j+1);
	}
    }
    return m.inverse();
}

} // namespace bot_loft

// Optional join supplies the cut rim vertex IDs. Return them in
// boundary edge order, beginning immediately after the seam.
bool bot_fit_periodic(ON_Brep &out, const bot_loft::Connectivity &top,
	double limit, double tolerance, bool allow_pole_turns, double &bound,
	std::vector<int> *join = nullptr);

#endif
// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
