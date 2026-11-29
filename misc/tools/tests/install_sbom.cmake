if(NOT DEFINED SBOM_TOOL OR NOT DEFINED TEST_ROOT OR NOT DEFINED INSTALL_SBOM_TEMPLATE)
  message(FATAL_ERROR "SBOM_TOOL, TEST_ROOT, and INSTALL_SBOM_TEMPLATE are required")
endif()

find_program(GIT_EXECUTABLE git REQUIRED)
file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY
  "${TEST_ROOT}/build/CMakeFiles"
  "${TEST_ROOT}/install/bin"
  "${TEST_ROOT}/install/share/doc"
  "${TEST_ROOT}/source")
file(WRITE "${TEST_ROOT}/install/bin/brlcad-test.txt" "BRL-CAD\n")
file(WRITE "${TEST_ROOT}/source/CMakeLists.txt" "cmake_minimum_required(VERSION 3.26)\n")
foreach(git_arguments
    "init"
    "config;user.name;SBOM Regression"
    "config;user.email;sbom@example.invalid"
    "config;commit.gpgsign;false"
    "add;CMakeLists.txt"
    "commit;-m;Initial")
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" ${git_arguments}
    WORKING_DIRECTORY "${TEST_ROOT}/source"
    RESULT_VARIABLE git_result
    OUTPUT_QUIET
    ERROR_QUIET
  )
  if(NOT git_result EQUAL 0)
    message(FATAL_ERROR "Unable to prepare the install-SBOM Git fixture")
  endif()
endforeach()

function(configure_install_sbom output allow_dirty bext_sbom_required)
  set(CMAKE_BINARY_DIR "${TEST_ROOT}/build")
  set(CMAKE_SOURCE_DIR "${TEST_ROOT}/source")
  set(DOC_DIR "share/doc")
  set(BRLCAD_SBOM_REVISION "test-revision")
  set(BRLCAD_SBOM_CREATED "2026-01-01T00:00:00Z")
  set(BRLCAD_SBOM_ALLOW_DIRTY "${allow_dirty}")
  set(BRLCAD_BEXT_SBOM_REQUIRED "${bext_sbom_required}")
  set(BRLCAD_SBOM_GIT_COMMAND "${GIT_EXECUTABLE}")
  set(BRLCAD_SBOM_EXECUTABLE "${SBOM_TOOL}")
  set(BRLCAD_VERSION "1.0.0")
  if(NOT DEFINED BRLCAD_BEXT_COMPONENT_MANIFEST)
    set(BRLCAD_BEXT_COMPONENT_MANIFEST "${TEST_ROOT}/missing-components.json")
  endif()
  if(NOT DEFINED BRLCAD_BEXT_SBOM)
    set(BRLCAD_BEXT_SBOM "${TEST_ROOT}/missing-dependencies.spdx.json")
  endif()
  configure_file("${INSTALL_SBOM_TEMPLATE}" "${output}" @ONLY)
endfunction()

function(configure_install_sbom_with_dependencies output)
  set(BRLCAD_BEXT_COMPONENT_MANIFEST "${TEST_ROOT}/components.json")
  set(BRLCAD_BEXT_SBOM "${TEST_ROOT}/dependencies.spdx.json")
  configure_install_sbom("${output}" OFF FALSE)
endfunction()

set(default_script "${TEST_ROOT}/build/install-sbom-default.cmake")
set(dirty_script "${TEST_ROOT}/build/install-sbom-dirty.cmake")
set(missing_dependency_script "${TEST_ROOT}/build/install-sbom-missing-dependencies.cmake")
configure_install_sbom("${default_script}" OFF FALSE)
configure_install_sbom("${dirty_script}" ON FALSE)
configure_install_sbom("${missing_dependency_script}" OFF TRUE)
set(output "${TEST_ROOT}/install/share/doc/brlcad.spdx.json")
set(installed_file "${TEST_ROOT}/install/bin/brlcad-test.txt")
set(script_arguments
  -DCMAKE_INSTALL_PREFIX=${TEST_ROOT}/install
  -DCMAKE_INSTALL_MANIFEST_FILES=${installed_file}
)

file(WRITE "${TEST_ROOT}/source/dirty.txt" "dirty\n")
file(WRITE "${output}" "stale\n")
execute_process(
  COMMAND "${CMAKE_COMMAND}" ${script_arguments} -P "${default_script}"
  RESULT_VARIABLE dirty_rejection_result
  ERROR_QUIET
)
if(dirty_rejection_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "Install SBOM did not reject dirty sources and remove stale output")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" ${script_arguments} -P "${dirty_script}"
  RESULT_VARIABLE dirty_override_result
)
if(NOT dirty_override_result EQUAL 0 OR NOT EXISTS "${output}")
  message(FATAL_ERROR "Install SBOM dirty-source override failed")
endif()
file(READ "${output}" dirty_sbom)
string(JSON source_info GET "${dirty_sbom}" packages 0 packageSourceInfo)
if(NOT source_info MATCHES "BRL-CAD source revision [0-9a-f]+-dirty-[0-9a-f]+$")
  message(FATAL_ERROR "Install SBOM dirty-source provenance is incomplete: ${source_info}")
endif()

file(REMOVE "${TEST_ROOT}/source/dirty.txt")
execute_process(
  COMMAND "${CMAKE_COMMAND}" ${script_arguments}
    -D_brlcad_spdx_validator=${GIT_EXECUTABLE}
    -P "${default_script}"
  RESULT_VARIABLE validation_result
  ERROR_QUIET
)
if(validation_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "Install SBOM validation failure left a publishable output")
endif()

file(WRITE "${output}" "stale\n")
execute_process(
  COMMAND "${CMAKE_COMMAND}" ${script_arguments} -P "${missing_dependency_script}"
  RESULT_VARIABLE missing_dependency_result
  ERROR_QUIET
)
if(NOT missing_dependency_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "Missing bext SBOM metadata prevented a compatible install or left stale output")
endif()

file(WRITE "${TEST_ROOT}/install/lib/zlib-test.txt" "zlib\n")
file(WRITE "${TEST_ROOT}/components.json" [=[
{
  "schema": "https://brlcad.org/schema/bext-component-manifest-v2",
  "platform": "regression-test",
  "install_root": "install",
  "generated_by": "bext",
  "files": [
    {"path": "lib/zlib-test.txt", "component": "zlib"}
  ],
  "packages": [
    {"component": "zlib", "id": "zlib/zlib", "spdx_id": "SPDXRef-Package-zlib", "primary": true, "output": "install"}
  ]
}
]=])
file(WRITE "${TEST_ROOT}/dependencies.spdx.json" [=[
{
  "spdxVersion": "SPDX-2.3",
  "dataLicense": "CC0-1.0",
  "SPDXID": "SPDXRef-DOCUMENT",
  "name": "bext-regression-test",
  "documentNamespace": "https://brlcad.org/sbom/install-regression-test",
  "creationInfo": {"created": "2026-01-01T00:00:00Z", "creators": ["Tool: regression-test"]},
  "packages": [
    {
      "name": "zlib",
      "SPDXID": "SPDXRef-Package-zlib",
      "versionInfo": "1.3.2",
      "downloadLocation": "https://zlib.net/zlib-1.3.2.tar.gz",
      "filesAnalyzed": false,
      "licenseConcluded": "Zlib",
      "licenseDeclared": "Zlib",
      "copyrightText": "NOASSERTION"
    }
  ],
  "relationships": []
}
]=])
set(dependency_script "${TEST_ROOT}/build/install-sbom-dependencies.cmake")
configure_install_sbom_with_dependencies("${dependency_script}")
execute_process(
  COMMAND "${CMAKE_COMMAND}"
    -DCMAKE_INSTALL_PREFIX=${TEST_ROOT}/install
    "-DCMAKE_INSTALL_MANIFEST_FILES=${installed_file};${TEST_ROOT}/install/lib/zlib-test.txt"
    -P "${dependency_script}"
  RESULT_VARIABLE dependency_result
)
if(NOT dependency_result EQUAL 0 OR NOT EXISTS "${output}")
  message(FATAL_ERROR "Install SBOM treated a staged bext file as BRL-CAD-owned")
endif()

# Exercise CMake's manifest semantics rather than supplying staged paths.
# DESTDIR staging is used by CPack's RPM generator and is unsupported on Windows.
if(NOT WIN32)
  file(SHA256 "${output}" unstaged_hash)
  set(install_project "${TEST_ROOT}/install-project")
  file(MAKE_DIRECTORY "${install_project}")
  file(WRITE "${install_project}/CMakeLists.txt"
    "cmake_minimum_required(VERSION 3.26)\n"
    "project(InstallSbomTest NONE)\n"
    "install(FILES \"${installed_file}\" DESTINATION bin)\n"
    "install(FILES \"${TEST_ROOT}/install/lib/zlib-test.txt\" DESTINATION lib)\n"
    "install(SCRIPT \"${dependency_script}\")\n")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${install_project}" -B "${install_project}/build"
    RESULT_VARIABLE configure_result
  )
  if(NOT configure_result EQUAL 0)
    message(FATAL_ERROR "Unable to configure the staged install-SBOM fixture")
  endif()

  set(install_prefix "${TEST_ROOT}/prefix")
  set(staging_root "${TEST_ROOT}/stage")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "DESTDIR=${staging_root}"
      "${CMAKE_COMMAND}" --install "${install_project}/build" --prefix "${install_prefix}"
    RESULT_VARIABLE staged_result
  )
  set(staged_output "${staging_root}${install_prefix}/share/doc/brlcad.spdx.json")
  if(NOT staged_result EQUAL 0 OR NOT EXISTS "${staged_output}")
    message(FATAL_ERROR "Install SBOM failed with DESTDIR staging")
  endif()
  file(SHA256 "${staged_output}" staged_hash)
  if(NOT staged_hash STREQUAL unstaged_hash)
    message(FATAL_ERROR "DESTDIR staging changed the installed SBOM")
  endif()
endif()

# CPack includes install scripts in one process across package generators.
# Alternate valid epochs and an absent variable to catch leaked saved state.
set(CMAKE_INSTALL_PREFIX "${TEST_ROOT}/install")
set(CMAKE_INSTALL_MANIFEST_FILES "${installed_file};${TEST_ROOT}/install/lib/zlib-test.txt")
foreach(expected_epoch IN ITEMS 0 unset 1 unset)
  if(expected_epoch STREQUAL "unset")
    unset(ENV{SOURCE_DATE_EPOCH})
  else()
    set(ENV{SOURCE_DATE_EPOCH} "${expected_epoch}")
  endif()
  include("${dependency_script}")
  if(expected_epoch STREQUAL "unset")
    if(DEFINED ENV{SOURCE_DATE_EPOCH})
      message(FATAL_ERROR "Install SBOM left SOURCE_DATE_EPOCH defined after an unset environment")
    endif()
  elseif(NOT DEFINED ENV{SOURCE_DATE_EPOCH} OR NOT "$ENV{SOURCE_DATE_EPOCH}" STREQUAL "${expected_epoch}")
    message(FATAL_ERROR "Install SBOM changed the caller's SOURCE_DATE_EPOCH")
  endif()
endforeach()
