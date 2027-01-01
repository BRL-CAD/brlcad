/*                 B R E P _ S U M M A R Y . C P P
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

// Match the release OpenCV ABI even when BRL-CAD defines DEBUG.
#ifdef DEBUG
#  undef DEBUG
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <iterator>
#include <memory>
#include "bu/file.h"
#include "brep_summary.h"
#include "brep/cdt.h"

namespace {

using Vec = cv::Vec3d;
using Color = cv::Vec3b;
const cv::Scalar background(35,22,11), paper(48,33,19), ink(251,243,234), muted(217,196,173);
const cv::Scalar gold(91,186,255), teal(202,226,55);

// Keep the original face index on every display triangle. Color
// transitions must describe the object, not the display triangulation.
struct Mesh {
    int *indices = nullptr;
    point_t *points = nullptr;
    vect_t *normals = nullptr;
    struct Range {
	const ON_NurbsSurface *surface = nullptr;
	size_t first = 0, end = 0;
    };
    std::vector<Range> ranges;
    std::vector<Vec> vertices;

    const ON_Brep &brep;
    cv::Matx33d axes;
    Vec center;
    double factor = 0;

    explicit Mesh(const ON_Brep &b) : brep(b) {}
    Mesh(const Mesh &) = delete;
    Mesh &operator=(const Mesh &) = delete;

    ~Mesh()
    {
	bu_free(indices,"summary faces");
	bu_free(points,"summary points");
	bu_free(normals,"summary normals");
    }

    void tessellate(const std::vector<int> &faces)
    {
	if (faces.empty())
	    return;

	// Closed, untrimmed NURBS are drawn from their spans. Running
	// CDT on them as well can exhaust the display budget before a
	// single trimmed face is drawn. SubBrep preserves input order.
	std::unique_ptr<ON_Brep> subset;
	if (faces.size() != size_t(brep.m_F.Count())) {
	    subset.reset(brep.SubBrep(int(faces.size()),faces.data()));
	    if (!subset)
		throw std::runtime_error("Cannot isolate trimmed summary faces");
	}
	brep_cdt_fast_options options;
	brep_cdt_fast_options_default(&options);
	options.allow_partial = 0;

	struct Output {
	    const std::vector<int> &faces;
	    std::vector<Range> &ranges;
	} output{faces,ranges};
	options.face_output_data = &output;
	options.face_output = [](int face, size_t start, size_t count, size_t, size_t, void *data) {
	    auto &out = *static_cast<Output *>(data);
	    auto &range = out.ranges[out.faces[face]];
	    range.first = start;
	    range.end = start+count;
	};
	int triangles = 0, count = 0;
	bg_tess_tol ttol = BG_TESS_TOL_INIT_TOL;
	bn_tol tol = BN_TOL_INIT_TOL;
	// Aim for one-pixel chords in the overview, with the standard
	// fast CDT working set and adaptive refinement limits.
	ttol.rel = 0.001;
	tol.dist = ON_ZERO_TOLERANCE;
	tol.dist_sq = tol.dist*tol.dist;
	if (brep_cdt_fast_ex(&indices,&triangles,&normals,&points,&count,subset ? subset.get() : &brep,-1,
		    &ttol,&tol,&options,nullptr) != BREP_CDT_FAST_OK ||
		!triangles || !count)
	    throw std::runtime_error("Unable to tessellate the B-Rep for the summary");

	for (int i : faces)
	    if (ranges[i].first == ranges[i].end)
		throw std::runtime_error("Missing summary face");
	vertices.reserve(count);
	for (int i = 0; i < count; ++i)
	    vertices.push_back(axes*Vec(points[i]));
    }

    void prepare()
    {
	// Look toward the broad side, tilting only for objects with
	// depth. Fit the projected bounds rather than the world box.
	ON_BoundingBox box;
	if (!brep.GetBoundingBox(box))
	    throw std::runtime_error("Invalid summary bounds");
	const auto extent = box.Diagonal();
	std::array<int,3> order = {0,1,2};
	std::stable_sort(order.begin(),order.end(),[&](int i, int j) {return extent[i] > extent[j];});
	if (!(extent[order[1]] > 0))
	    throw std::runtime_error("Degenerate summary bounds");
	const double depth = extent[order[2]]/extent[order[1]];
	Vec z(0,0,0), up(0,0,0);
	z[order[2]] = 1;
	z[order[0]] = 0.4*depth;
	z[order[1]] = 0.25*depth;
	up[order[1]] = 1;
	z = cv::normalize(z);
	const Vec x = cv::normalize(up.cross(z)), y = x.cross(z);
	axes = cv::Matx33d(x[0],x[1],x[2],y[0],y[1],y[2],z[0],z[1],z[2]);
	Vec lo{}, hi{};
	bool first = true;
	auto extend = [&](const Vec &q) {
	    for (int k = 0; k < 3; ++k) {
		if (!std::isfinite(q[k]))
		    throw std::runtime_error("Invalid summary coordinates");
		lo[k] = first ? q[k] : std::min(lo[k],q[k]);
		hi[k] = first ? q[k] : std::max(hi[k],q[k]);
	    }
	    first = false;
	};
	std::vector<int> trimmed;
	ranges.resize(brep.m_F.Count());
	for (int i = 0; i < brep.m_F.Count(); ++i) {
	    const auto &face = brep.m_F[i];
	    const auto *s = ON_NurbsSurface::Cast(face.SurfaceOf());
	    if (!s || !(face.IsClosed(0) || face.IsClosed(1)) || !brep.FaceIsSurface(i)) {
		trimmed.push_back(i);
		continue;
	    }
	    // Bound the full surface by its projected control hull.
	    ranges[i].surface = s;
	    for (int j = 0; j < s->CVCount(1); ++j)
		for (int k = 0; k < s->CVCount(0); ++k) {
		    ON_3dPoint p;
		    if (!s->GetCV(k,j,p) || !p.IsValid())
			throw std::runtime_error("Invalid summary surface controls");
		    extend(axes*Vec(p.x,p.y,p.z));
		}
	}
	tessellate(trimmed);
	for (const auto &q : vertices)
	    extend(q);
	center = (hi+lo)*0.5;
	const double span = std::max(hi[0]-lo[0],hi[1]-lo[1]);
	if (!(span > 0))
	    throw std::runtime_error("Empty summary view");
	factor = 0.96/span;
	for (auto &v : vertices)
	    v = (v-center)*factor;
    }
};

// The display manager need not be running. Keep depth and face IDs
// together so hidden interfaces cannot attract the detail view.
struct View {
    cv::Mat image, depth, ids;

    View(const Mesh &mesh, cv::Size size, const cv::Rect2d &window)
    {
	constexpr int samples = 2;
	const auto pixels = size*samples;
	depth = cv::Mat(pixels,CV_32F,cv::Scalar(-std::numeric_limits<float>::max()));
	ids = cv::Mat(pixels,CV_32S,cv::Scalar(-1));
	image = cv::Mat(pixels,CV_8UC3,background);
	const double scale = pixels.width/window.width;
	const Vec origin(window.x,window.y,0);
	auto project = [&](int i) { return (mesh.vertices[i]-origin)*scale; };
	for (int face = 0; face < mesh.brep.m_F.Count(); ++face) {
	    const auto &r = mesh.ranges[face];
	    if (r.surface) {
		draw_surface(mesh,*r.surface,face,origin,scale);
		continue;
	    }
	    for (size_t i = r.first; i < r.end; ++i) {
		const int *t = mesh.indices+3*i;
		draw(project(t[0]),project(t[1]),project(t[2]),face);
	    }
	}
	for (int y = 1; y < ids.rows; ++y) {
	    const int *row = ids.ptr<int>(y), *prev = ids.ptr<int>(y-1);
	    auto *rgb = image.ptr<Color>(y);
	    for (int x = 1; x < ids.cols; ++x)
		if (row[x] != row[x-1] || row[x] != prev[x])
		    rgb[x] *= 0.35;
	}
	cv::resize(image,image,size,0,0,cv::INTER_AREA);
    }

    // Evaluate each univariate basis once per sample. Separating
    // the two directions avoids a span search and a full surface
    // evaluation at every grid intersection.
    struct Basis {
	int order;
	std::vector<int> start;
	std::vector<double> weights;

	Basis(const ON_NurbsSurface &s, int dir) : order(s.Order(dir))
	{
	    const int degree = order-1;
	    const int steps = degree > 1 ? 2*degree : 1;
	    const double *knots = s.Knot(dir);
	    std::vector<double> basis(size_t(order)*order);
	    auto sample = [&](int span, double t) {
		if (!ON_EvaluateNurbsBasis(order,knots+span,t,basis.data()))
		    throw std::runtime_error("Invalid summary surface spans");
		start.push_back(span);
		weights.insert(weights.end(),basis.begin(),basis.begin()+order);
	    };
	    const int last = s.CVCount(dir)-order;
	    for (int i = 0; i <= last; ++i) {
		const double a = knots[i+degree-1], b = knots[i+degree];
		if (b > a)
		    for (int j = 0; j < steps; ++j)
			sample(i,a+(b-a)*j/steps);
	    }
	    sample(last,knots[last+degree]);
	}

	cv::Vec4d blend(const cv::Vec4d *p, size_t i, size_t stride = 1) const
	{
	    cv::Vec4d q{};
	    const double *w = weights.data()+i*order;
	    for (int k = 0; k < order; ++k)
		q += p[(start[i]+k)*stride]*w[k];
	    return q;
	}
    };

    void draw_surface(const Mesh &mesh, const ON_NurbsSurface &s, int face,
	    const Vec &origin, double scale)
    {
	const Basis u(s,0), v(s,1);
	// Use homogeneous screen coordinates so rational surfaces keep
	// their weights until after both basis sums.
	const int width = s.CVCount(0);
	std::vector<cv::Vec4d> net(size_t(width)*s.CVCount(1)), curve(width);
	for (int j = 0; j < s.CVCount(1); ++j)
	    for (int i = 0; i < width; ++i) {
		ON_4dPoint p;
		if (!s.GetCV(i,j,p) || !p.IsValid() || !(p.w > 0))
		    throw std::runtime_error("Invalid summary surface weight");
		const Vec q = ((mesh.axes*Vec(p.x,p.y,p.z)-mesh.center*p.w)*mesh.factor-origin*p.w)*scale;
		net[size_t(j)*width+i] = {q[0],q[1],q[2],p.w};
	    }

	// Two consecutive rows outside the same window edge cannot
	// contribute a triangle. Keep the last rejected control row
	// so a strip entering the detail window still draws in full.
	std::vector<Vec> previous(u.start.size()), row(u.start.size());
	auto evaluate = [&](std::vector<Vec> &points, const std::vector<cv::Vec4d> &controls) {
	    for (size_t i = 0; i < points.size(); ++i) {
		const auto p = u.blend(controls.data(),i);
		if (!(p[3] > 0))
		    throw std::runtime_error("Cannot evaluate summary surface");
		points[i] = Vec(p[0],p[1],p[2])/p[3];
	    }
	};
	std::vector<cv::Vec4d> prior(width);
	enum { left = 1, right = 2, above = 4, below = 8 };
	int outside = 0;
	bool ready = false;
	for (size_t j = 0; j < v.start.size(); ++j) {
	    int mask = left|right|above|below;
	    for (int i = 0; i < width; ++i) {
		const auto p = v.blend(net.data()+i,j,width);
		curve[i] = p;
		mask &= (p[0] < 0 ? left : p[0] >= image.cols*p[3] ? right : 0)
		    | (p[1] < 0 ? above : p[1] >= image.rows*p[3] ? below : 0);
	    }
	    if (j && !(outside & mask)) {
		if (!ready)
		    evaluate(previous,prior);
		evaluate(row,curve);
		for (size_t i = 1; i < row.size(); ++i) {
		    draw(previous[i-1],previous[i],row[i],face);
		    draw(previous[i-1],row[i],row[i-1],face);
		}
		previous.swap(row);
		ready = true;
	    } else {
		ready = false;
	    }
	    prior.swap(curve);
	    outside = mask;
	}
    }

    void draw(Vec a, Vec b, Vec c, int face)
    {
	if (std::max({a[0],b[0],c[0]}) < 0 || std::min({a[0],b[0],c[0]}) >= image.cols)
	    return;
	if (a[1] > b[1]) std::swap(a,b);
	if (b[1] > c[1]) std::swap(b,c);
	if (a[1] > b[1]) std::swap(a,b);
	const int bottom = std::min(image.rows,int(std::ceil(c[1])));
	int top = std::max(0,int(std::ceil(a[1])));
	if (top >= bottom)
	    return;
	Vec n;
	Color color;
	bool shaded = false;
	static const Color palette[] = {{206,231,48},{68,170,244},{255,178,84},{112,115,248},
	    {250,223,112},{255,137,160},{103,231,187},{74,136,255},{118,220,254},{171,212,80}};
	static const Vec light = cv::normalize(Vec(-0.4,-0.55,0.74));
	for (int y = top; y < bottom; ++y) {
	    auto cut = [y](const Vec &p, const Vec &q) {
		return p[0]+(q[0]-p[0])*((y-p[1])/(q[1]-p[1]));
	    };
	    const double l = cut(a,c), r = y < b[1] ? cut(a,b) : cut(b,c);
	    int x = std::max(0,int(std::ceil(std::min(l,r))));
	    const int last = std::min(image.cols,int(std::ceil(std::max(l,r))));
	    if (x >= last)
		continue;
	    // Most subpixel triangles never reach a sample.
	    if (!shaded) {
		n = (b-a).cross(c-a);
		if (ZERO(n[2]))
		    return;
		if (n[2] < 0) n = -n;
		n = cv::normalize(n);
		const double diffuse = std::max(0.0,n.dot(light));
		color = palette[size_t(face)%std::size(palette)]*(0.48+0.52*diffuse);
		shaded = true;
	    }
	    auto *z = depth.ptr<float>(y);
	    auto *row = ids.ptr<int>(y);
	    auto *rgb = image.ptr<Color>(y);
	    for (; x < last; ++x) {
		const double value = a[2]-((x-a[0])*n[0]+(y-a[1])*n[1])/n[2];
		if (value > z[x]) {
		    z[x] = float(value);
		    row[x] = face;
		    rgb[x] = color;
		}
	    }
	}
    }

    cv::Rect2d detail(double aspect) const
    {
	// Score overlapping windows at several scales. Favor visible
	// face boundaries with material on both sides. Reward coverage
	// so a sparse silhouette or isolated sliver cannot win on edges
	// alone. Center the view on ties, including a single broad face.
	double best = -1;
	cv::Rect2d result;
	constexpr int stride = 8;
	for (int zoom : {3,4,6}) {
	    const int w = ids.cols/zoom, h = int(w/aspect);
	    for (int j = 0; j+h <= ids.rows; j += h/4) {
		for (int i = 0; i+w <= ids.cols; i += w/4) {
		    int area = 0, edges = 0, total = 0;
		    for (int y = j+stride; y < j+h; y += stride) {
			for (int x = i+stride; x < i+w; x += stride) {
			    ++total;
			    const int f = ids.at<int>(y,x);
			    if (f < 0) continue;
			    ++area;
			    for (int g : {ids.at<int>(y-stride,x),ids.at<int>(y,x-stride)})
				if (g >= 0 && g != f)
				    ++edges;
			}
		    }
		    const double cx = (i+w*0.5)/ids.cols-0.5, cy = (j+h*0.5)/ids.rows-0.5;
		    const double score = (area+edges)/double(total)-ON_SQRT_EPSILON*(cx*cx+cy*cy);
		    if (score > best) {
			best = score;
			result = cv::Rect2d(double(i)/ids.cols-0.5,double(j)/ids.rows-0.5,
				double(w)/ids.cols,double(h)/ids.rows);
		    }
		}
	    }
	}
	return result;
    }
};

// Use decimal units for database record sizes, independent of the
// model's length units. Keep byte counts for small objects.
std::string
storage(size_t bytes)
{
    constexpr double kb = 1000, mb = kb*kb;
    if (bytes < kb)
	return std::to_string(bytes)+" bytes";
    if (bytes < mb)
	return cv::format("%.1f kB",bytes/kb);
    return cv::format("%.1f MB",bytes/mb);
}

// Read the stored title as well as the optional attribution fields.
// An attr edit can be newer than the title cached at database open.
std::vector<std::string>
credits(db_i *db)
{
    auto *global = db_lookup(db,DB5_GLOBAL_OBJECT_NAME,LOOKUP_QUIET);
    if (!global)
	return {};
    bu_attribute_value_set avs = BU_AVS_INIT_ZERO;
    if (db5_get_attributes(db,&avs,global) < 0)
	throw std::runtime_error("Cannot read database credits");
    std::unique_ptr<bu_attribute_value_set,decltype(&bu_avs_free)> release(&avs,bu_avs_free);
    std::vector<std::string> lines;
    for (const char *key : {"title","author","license"}) {
	const char *value = bu_avs_get(&avs,key);
	if (!value || (BU_STR_EQUAL(key,"title") && BU_STR_EQUIV(value,"Untitled BRL-CAD Database")))
	    continue;
	std::string text(value);
	for (char &c : text)
	    if (c == '\n' || c == '\r' || c == '\t')
		c = ' ';
	if (text.find_first_not_of(' ') == std::string::npos)
	    continue;
	if (BU_STR_EQUAL(key,"author"))
	    text = "Author    /    "+text;
	if (BU_STR_EQUAL(key,"license"))
	    text = "License    /    "+text;
	lines.push_back(text);
    }
    return lines;
}

} // namespace

void
bot_brep_summary(db_i *db, const directory *input, const char *name, const rt_bot_internal &bot,
	const char *path, double seconds, int argc, const char *const *argv)
{
    // Read the committed object for the exact storage size and
    // display geometry. The converter has released its in-memory copy.
    auto *output = db_lookup(db,name,LOOKUP_QUIET);
    rt_db_internal intern;
    RT_DB_INTERNAL_INIT(&intern);
    if (!output || rt_db_get_internal(&intern,output,db,nullptr) != ID_BREP)
	throw std::runtime_error("Cannot read the converted B-Rep for the summary");
    std::unique_ptr<rt_db_internal,decltype(&rt_db_free_internal)> release(&intern,rt_db_free_internal);
    const auto &b = *static_cast<rt_brep_internal *>(intern.idb_ptr)->brep;
    Mesh mesh(b);
    size_t controls = 0;
    const int faces = b.m_F.Count();
    for (int i = 0; i < b.m_S.Count(); ++i) {
	auto *s = ON_NurbsSurface::Cast(b.m_S[i]);
	if (s)
	    controls += s->CVCount();
    }
    mesh.prepare();

    constexpr int margin = 40, side = 1440, panel = 840;
    constexpr int x = side+2*margin;
    const cv::Size detail_size(panel,560);
    cv::Mat page(side+2*margin,x+panel+margin,CV_8UC3,paper);
    // Reserve space outside the model so credits cannot cover geometry.
    const auto credit = credits(db);
    constexpr int line_height = 52;
    const int view = side-line_height*int(credit.size());
    const int left = margin+(side-view)/2;
    View overview(mesh,{view,view},{-0.5,-0.5,1,1});
    const auto focus = overview.detail(double(panel)/detail_size.height);
    View detail(mesh,detail_size,focus);
    page(cv::Rect(margin,margin,side,view)).setTo(background);
    overview.image.copyTo(page(cv::Rect(left,margin,view,view)));
    detail.image.copyTo(page(cv::Rect(cv::Point(x,margin+side-detail_size.height),detail_size)));
    const cv::Rect roi(left+int((focus.x+0.5)*view),margin+int((focus.y+0.5)*view),
	    int(view*focus.width),int(view*focus.height));
    cv::rectangle(page,roi,paper,5);
    cv::rectangle(page,roi,teal,2);

    cv::FontFace font("sans");
    auto label = [&](int offset, int baseline, int height, const cv::Scalar &color,
	    const std::string &text, int width = 0) {
	if (!width) width = panel;
	const int measured = cv::getTextSize(cv::Size(),text,cv::Point(),font,height,
		0,cv::PUT_TEXT_ALIGN_LEFT).width;
	if (measured > width)
	    height = std::max(1,int(height*(double(width)/measured)));
	cv::putText(page,text,{offset,baseline},color,font,height,0,cv::PUT_TEXT_ALIGN_LEFT);
    };
    auto rule = [&](int y) { cv::line(page,{x,y},{x+panel,y},cv::Scalar(100,81,60),2); };
    for (size_t i = 0; i < credit.size(); ++i)
	label(margin,margin+view+line_height*int(i+1),36,i ? muted : ink,credit[i],side);
    label(x,82,42,teal,"BRL-CAD    /    bot brep");
    label(x,185,86,ink,name);
    label(x,250,38,muted,"Source    /    "+std::string(input->d_namep));
    rule(305);
    constexpr int column = panel/2;
    auto stats = [&](int col, const cv::Scalar &color, const std::string &title,
	    size_t count, const char *unit, const std::string &extra, size_t bytes) {
	const int room = column-margin;
	label(x+col,390,38,color,title,room);
	label(x+col,488,80,ink,std::to_string(count),room);
	label(x+col,545,38,muted,unit,room);
	label(x+col,615,38,ink,extra,room);
	label(x+col,668,38,ink,storage(bytes),room);
    };
    stats(0,gold,"TRIANGLE MESH",bot.num_faces,"triangles",
	    std::to_string(bot.num_vertices)+" vertices",input->d_len);
    stats(column,teal,"NURBS BREP",faces,"faces",
	    std::to_string(controls)+" NURBS controls",output->d_len);
    rule(704);
    label(x,763,46,gold,cv::format("%.3f s    /    conversion",seconds));

    // Keep each option with its value. Leave the report path out of
    // shareable images, including when passed as --summary=filename.
    std::vector<std::string> lines;
    constexpr int text_height = 34;
    for (int i = 0; i < argc; ++i) {
	std::string arg(argv[i]);
	if (arg == "--summary") {
	    ++i;
	    continue;
	}
	if (arg.rfind("--summary=",0) == 0)
	    continue;
	if (i+1 < argc && argv[i+1][0] != '-')
	    arg += " "+std::string(argv[++i]);
	const auto next = lines.empty() ? arg : lines.back()+"   "+arg;
	if (lines.empty() || cv::getTextSize(cv::Size(),next,cv::Point(),font,text_height,
		    0,cv::PUT_TEXT_ALIGN_LEFT).width > panel)
	    lines.push_back(arg);
	else
	    lines.back() = next;
    }
    if (lines.empty())
	lines.push_back("Default conversion options");
    constexpr int options_top = 780, options_bottom = 900;
    const int spacing = std::max(2,(options_bottom-options_top)/int(lines.size()));
    for (size_t i = 0; i < lines.size(); ++i)
	label(x,options_top+int(i)*spacing+spacing*4/5,
		std::min(text_height,spacing*4/5),muted,lines[i]);
    std::vector<unsigned char> data;
    if (!cv::imencode(".png",page,data))
	throw std::runtime_error("Cannot encode the summary PNG");
    // An existing file must survive even a race with another writer.
    FILE *file = std::fopen(path,"wbx");
    if (!file)
	throw std::runtime_error("Cannot create a new summary file");
    const size_t written = std::fwrite(data.data(),1,data.size(),file);
    if (std::fclose(file) || written != data.size()) {
	bu_file_delete(path);
	throw std::runtime_error("Cannot finish writing the summary PNG");
    }
}

// Local Variables:
// tab-width: 8
// mode: C++
// c-basic-offset: 4
// indent-tabs-mode: t
// c-file-style: "stroustrup"
// End:
// ex: shiftwidth=4 tabstop=8
