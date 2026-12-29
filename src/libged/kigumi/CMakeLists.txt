cmake_minimum_required(VERSION 3.22)
project(KigumiCheck LANGUAGES CXX)

include(CMakeFindDependencyMacro)
find_package(kigumi CONFIG QUIET)
if(NOT kigumi_FOUND OR NOT TARGET kigumi::kigumi)
  file(WRITE "${CMAKE_BINARY_DIR}/package.txt" "")
  return()
endif()
file(WRITE "${CMAKE_BINARY_DIR}/package.txt" "${kigumi_DIR}\n")

# Compile and link only.  The probe must also work when cross compiling.
# Keep the probe independent of libbu, which has yet to be built.
file(CONFIGURE OUTPUT check.cpp CONTENT [=[
// A dependency's compile features may raise CMake's requested standard.
#ifdef _MSVC_LANG
static_assert(_MSVC_LANG == 201703L, "Kigumi must build as C++17");
#else
static_assert(__cplusplus == 201703L, "Kigumi must build as C++17");
#endif

#include <CGAL/Exact_predicates_exact_constructions_kernel.h>
#include <kigumi/Corefine.h>
#include <kigumi/Point_list.h>
#include <kigumi/Side_of_triangle_soup.h>

#include <cstddef>
#include <iterator>
#include <vector>

// Earlier releases implement the operation without advertising it.
#if defined(KIGUMI_HAS_LEFT_ONLY_COREFINEMENT) && !KIGUMI_HAS_LEFT_ONLY_COREFINEMENT
#  error Kigumi has disabled one-sided corefinement
#endif

int
main()
{
    using Kernel = CGAL::Exact_predicates_exact_constructions_kernel;
    using Soup = kigumi::Triangle_soup<Kernel, std::size_t>;
    Soup sheet, cutter;
    auto face = sheet.add_face({sheet.add_vertex({0, 0, 0}), sheet.add_vertex({1, 0, 0}),
			       sheet.add_vertex({0, 1, 0})});
    kigumi::Corefine split{sheet, cutter, kigumi::Corefine_mode::LEFT_ONLY};
    std::vector<kigumi::Face> pieces;
    split.get_left_faces(face, std::back_inserter(pieces));
    auto points = split.take_points();
    kigumi::Point_list<Kernel> vertices;
    vertices.start_uniqueness_check();
    auto id = vertices.insert(points.front());
    std::vector<const Soup::Leaf *> hits;
    sheet.aabb_tree().get_intersecting_leaves(std::back_inserter(hits), vertices.at(id).bbox());
    kigumi::Side_of_triangle_soup<Kernel, std::size_t> side;
    return side(sheet, points.front()) != CGAL::ON_ORIENTED_BOUNDARY;
}
]=] @ONLY)
add_executable(check_kigumi "${CMAKE_CURRENT_BINARY_DIR}/check.cpp")
set_target_properties(check_kigumi PROPERTIES
  CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_definitions(check_kigumi PRIVATE CGAL_LICENSE_ERROR)
target_link_libraries(check_kigumi PRIVATE kigumi::kigumi)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
