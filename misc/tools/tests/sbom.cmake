if(NOT DEFINED SBOM_TOOL OR NOT DEFINED TEST_ROOT)
  message(FATAL_ERROR "SBOM_TOOL and TEST_ROOT are required")
endif()

file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY "${TEST_ROOT}/install/bin" "${TEST_ROOT}/install/lib" "${TEST_ROOT}/install/share/doc")
file(WRITE "${TEST_ROOT}/install/bin/brlcad-test.txt" "BRL-CAD\n")
file(WRITE "${TEST_ROOT}/install/lib/zlib-test.txt" "zlib\n")
file(WRITE "${TEST_ROOT}/project-files.txt" "${TEST_ROOT}/install/bin/brlcad-test.txt\n")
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
    {"component": "zlib", "id": "zlib/zlib", "spdx_id": "SPDXRef-Package-zlib", "primary": true, "output": "install"},
    {"component": "eigen", "id": "eigen/eigen", "spdx_id": "SPDXRef-Package-eigen", "primary": true, "output": "noinstall"},
    {"component": "eigen", "id": "eigen/eigen#unused", "spdx_id": "SPDXRef-Package-eigen-unused", "primary": false, "output": "noinstall"}
  ]
}
]=])
file(WRITE "${TEST_ROOT}/dependencies.spdx.json" [=[
{
  "spdxVersion": "SPDX-2.3",
  "dataLicense": "CC0-1.0",
  "SPDXID": "SPDXRef-DOCUMENT",
  "name": "bext-regression-test",
  "documentNamespace": "https://brlcad.org/sbom/regression-test",
  "creationInfo": {
    "created": "2026-01-01T00:00:00Z",
    "creators": ["Tool: regression-test"]
  },
  "packages": [
    {
      "name": "zlib",
      "SPDXID": "SPDXRef-Package-zlib",
      "versionInfo": "1.3.2",
      "downloadLocation": "https://zlib.net/zlib-1.3.2.tar.gz",
      "filesAnalyzed": false,
      "primaryPackagePurpose": "LIBRARY",
      "licenseConcluded": "Zlib",
      "licenseDeclared": "Zlib",
      "copyrightText": "NOASSERTION"
    },
    {
      "name": "unused bundled source",
      "SPDXID": "SPDXRef-Package-zlib-unused",
      "versionInfo": "1.0",
      "downloadLocation": "NOASSERTION",
      "filesAnalyzed": false,
      "primaryPackagePurpose": "LIBRARY",
      "licenseConcluded": "NOASSERTION",
      "licenseDeclared": "NOASSERTION",
      "copyrightText": "NOASSERTION",
      "comment": "bext project: zlib; output: install"
    },
    {
      "name": "Eigen",
      "SPDXID": "SPDXRef-Package-eigen",
      "versionInfo": "5.0.1",
      "downloadLocation": "https://gitlab.com/libeigen/eigen/-/archive/5.0.1/eigen-5.0.1.tar.gz",
      "filesAnalyzed": false,
      "primaryPackagePurpose": "LIBRARY",
      "licenseConcluded": "MPL-2.0 AND BSD-3-Clause",
      "licenseDeclared": "MPL-2.0 AND BSD-3-Clause",
      "copyrightText": "NOASSERTION"
    },
    {
      "name": "unused Eigen subcomponent",
      "SPDXID": "SPDXRef-Package-eigen-unused",
      "versionInfo": "1.0",
      "downloadLocation": "NOASSERTION",
      "filesAnalyzed": false,
      "primaryPackagePurpose": "LIBRARY",
      "licenseConcluded": "NOASSERTION",
      "licenseDeclared": "NOASSERTION",
      "copyrightText": "NOASSERTION"
    }
  ],
  "relationships": [
    {
      "spdxElementId": "SPDXRef-DOCUMENT",
      "relationshipType": "DESCRIBES",
      "relatedSpdxElement": "SPDXRef-Package-zlib"
    },
    {
      "spdxElementId": "SPDXRef-DOCUMENT",
      "relationshipType": "DESCRIBES",
      "relatedSpdxElement": "SPDXRef-Package-eigen"
    },
    {
      "spdxElementId": "SPDXRef-Package-eigen",
      "relationshipType": "CONTAINS",
      "relatedSpdxElement": "SPDXRef-Package-eigen-unused"
    }
  ]
}
]=])
set(output "${TEST_ROOT}/install/share/doc/brlcad.spdx.json")
set(arguments
  --install-root "${TEST_ROOT}/install"
  --project-manifest "${TEST_ROOT}/project-files.txt"
  --component-manifest "${TEST_ROOT}/components.json"
  --dependency-sbom "${TEST_ROOT}/dependencies.spdx.json"
  --incorporated-component eigen
  --incorporated-component zlib
  --output "${output}"
  --version 1.0.0
  --revision 0123456789abcdef
  --created 2026-01-01T00:00:00Z
)

execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE first_result)
if(NOT first_result EQUAL 0 OR NOT EXISTS "${output}")
  message(FATAL_ERROR "Initial SBOM generation failed")
endif()
file(SHA256 "${output}" first_hash)
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE second_result)
file(SHA256 "${output}" second_hash)
if(NOT second_result EQUAL 0 OR NOT first_hash STREQUAL second_hash)
  message(FATAL_ERROR "SBOM generation is not reproducible")
endif()
file(READ "${output}" sbom)
string(JSON file_count LENGTH "${sbom}" files)
if(NOT file_count EQUAL 2)
  message(FATAL_ERROR "SBOM does not identify every installed file")
endif()

set(zlib_file_id "")
math(EXPR file_last "${file_count} - 1")
foreach(index RANGE ${file_last})
  string(JSON file_name GET "${sbom}" files ${index} fileName)
  if(file_name STREQUAL "./lib/zlib-test.txt")
    string(JSON zlib_file_id GET "${sbom}" files ${index} SPDXID)
  endif()
endforeach()
if(NOT zlib_file_id)
  message(FATAL_ERROR "SBOM omits the installed dependency file")
endif()
file(SHA256 "${TEST_ROOT}/install/lib/zlib-test.txt" expected_sha256)
set(zlib_sha256 "")
foreach(index RANGE ${file_last})
  string(JSON file_name GET "${sbom}" files ${index} fileName)
  if(NOT file_name STREQUAL "./lib/zlib-test.txt")
    continue()
  endif()
  string(JSON checksum_count LENGTH "${sbom}" files ${index} checksums)
  math(EXPR checksum_last "${checksum_count} - 1")
  foreach(checksum_index RANGE ${checksum_last})
    string(JSON algorithm GET "${sbom}" files ${index} checksums ${checksum_index} algorithm)
    if(algorithm STREQUAL "SHA256")
      string(JSON zlib_sha256 GET "${sbom}" files ${index} checksums ${checksum_index} checksumValue)
    endif()
  endforeach()
endforeach()
if(NOT zlib_sha256 STREQUAL expected_sha256)
  message(FATAL_ERROR "SBOM does not contain the installed file SHA-256")
endif()

string(JSON package_count LENGTH "${sbom}" packages)
math(EXPR package_last "${package_count} - 1")
set(zlib_package_analyzed FALSE)
set(eigen_package_found FALSE)
set(eigen_package_analyzed TRUE)
set(eigen_subcomponent_found FALSE)
set(unused_package_found FALSE)
foreach(index RANGE ${package_last})
  string(JSON package_id GET "${sbom}" packages ${index} SPDXID)
  if(package_id STREQUAL "SPDXRef-Package-zlib")
    string(JSON zlib_package_analyzed GET "${sbom}" packages ${index} filesAnalyzed)
    string(JSON zlib_comment GET "${sbom}" packages ${index} comment)
  elseif(package_id STREQUAL "SPDXRef-Package-eigen")
    set(eigen_package_found TRUE)
    string(JSON eigen_package_analyzed GET "${sbom}" packages ${index} filesAnalyzed)
  elseif(package_id STREQUAL "SPDXRef-Package-eigen-unused")
    set(eigen_subcomponent_found TRUE)
  elseif(package_id STREQUAL "SPDXRef-Package-zlib-unused")
    set(unused_package_found TRUE)
  endif()
endforeach()
if(NOT zlib_package_analyzed)
  message(FATAL_ERROR "Installed dependency package is not marked as analyzed")
endif()
# A library incorporated into a binary may also own a license file.
if(NOT zlib_comment MATCHES "installed files attributed to bext project zlib" OR
    NOT zlib_comment MATCHES "incorporated into BRL-CAD binaries from bext project zlib")
  message(FATAL_ERROR "Missing file ownership or incorporation in the package comment")
endif()
if(NOT eigen_package_found OR eigen_package_analyzed)
  message(FATAL_ERROR "Incorporated dependency package is not retained without analyzed files")
endif()
if(eigen_subcomponent_found)
  message(FATAL_ERROR "Unused subcomponent of an incorporated dependency was retained")
endif()
if(unused_package_found)
  message(FATAL_ERROR "Installed SBOM retained an unselected dependency package")
endif()

string(JSON relationship_count LENGTH "${sbom}" relationships)
math(EXPR relationship_last "${relationship_count} - 1")
set(zlib_contains_file FALSE)
set(eigen_dependency FALSE)
foreach(index RANGE ${relationship_last})
  string(JSON source GET "${sbom}" relationships ${index} spdxElementId)
  string(JSON type GET "${sbom}" relationships ${index} relationshipType)
  string(JSON target GET "${sbom}" relationships ${index} relatedSpdxElement)
  if(source STREQUAL "SPDXRef-Package-zlib" AND type STREQUAL "CONTAINS" AND target STREQUAL zlib_file_id)
    set(zlib_contains_file TRUE)
  elseif(source STREQUAL "SPDXRef-Package-BRL-CAD" AND type STREQUAL "DEPENDS_ON" AND
      target STREQUAL "SPDXRef-Package-eigen")
    set(eigen_dependency TRUE)
  endif()
endforeach()
if(NOT zlib_contains_file)
  message(FATAL_ERROR "Installed dependency file is not attributed to its package")
endif()
if(NOT eigen_dependency)
  message(FATAL_ERROR "BRL-CAD does not depend on the incorporated dependency package")
endif()

file(APPEND "${TEST_ROOT}/project-files.txt" "${TEST_ROOT}/install/lib/zlib-test.txt\n")
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE ownership_result ERROR_QUIET)
if(ownership_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "SBOM generation did not reject conflicting file ownership")
endif()
file(WRITE "${TEST_ROOT}/project-files.txt" "${TEST_ROOT}/install/bin/brlcad-test.txt\n")

file(READ "${TEST_ROOT}/components.json" valid_component_manifest)
string(REPLACE "SPDXRef-Package-zlib" "SPDXRef-Package-missing" invalid_component_manifest "${valid_component_manifest}")
file(WRITE "${TEST_ROOT}/components.json" "${invalid_component_manifest}")
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE missing_package_result ERROR_QUIET)
if(missing_package_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "SBOM generation did not reject an unavailable selected dependency package")
endif()
file(WRITE "${TEST_ROOT}/components.json" "${valid_component_manifest}")

string(REPLACE
  [=["primary": true]=]
  [=["primary": "true"]=]
  malformed_package_manifest "${valid_component_manifest}")
file(WRITE "${TEST_ROOT}/components.json" "${malformed_package_manifest}")
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE malformed_package_result ERROR_QUIET)
if(malformed_package_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "SBOM generation did not reject a malformed package mapping")
endif()

string(REPLACE
  [=["output": "install"]=]
  [=["output": "invalid"]=]
  malformed_output_manifest "${valid_component_manifest}")
file(WRITE "${TEST_ROOT}/components.json" "${malformed_output_manifest}")
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE malformed_output_result ERROR_QUIET)
if(malformed_output_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "SBOM generation did not reject an invalid package output")
endif()

string(REPLACE
  [=[{"component": "zlib", "id": "zlib/zlib", "spdx_id": "SPDXRef-Package-zlib", "primary": true, "output": "install"}]=]
  [=[{"component": "zlib", "id": "zlib/zlib", "spdx_id": "SPDXRef-Package-zlib", "primary": true, "output": "install"},
    {"component": "zlib", "id": "zlib/alternate", "spdx_id": "SPDXRef-Package-zlib-alternate", "primary": true, "output": "install"}]=]
  duplicate_primary_manifest "${valid_component_manifest}")
file(WRITE "${TEST_ROOT}/components.json" "${duplicate_primary_manifest}")
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE duplicate_primary_result ERROR_QUIET)
if(duplicate_primary_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "SBOM generation did not reject duplicate primary packages")
endif()
file(WRITE "${TEST_ROOT}/components.json" "${valid_component_manifest}")

file(WRITE "${TEST_ROOT}/install/unattributed.txt" "unattributed\n")
execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE audit_result ERROR_QUIET)
if(audit_result EQUAL 0 OR EXISTS "${output}")
  message(FATAL_ERROR "SBOM generation did not reject unattributed content")
endif()
file(REMOVE "${TEST_ROOT}/install/unattributed.txt")

if(UNIX)
  file(CREATE_LINK "zlib-test.txt" "${TEST_ROOT}/install/lib/zlib-link.txt"
    SYMBOLIC RESULT link_result)
  if(link_result)
    message(FATAL_ERROR "Unable to create SBOM symlink test fixture: ${link_result}")
  endif()
  string(REPLACE
    [=[{"path": "lib/zlib-test.txt", "component": "zlib"}]=]
    [=[{"path": "lib/zlib-test.txt", "component": "zlib"},
    {"path": "lib/zlib-link.txt", "component": "zlib"}]=]
    symlink_component_manifest "${valid_component_manifest}")
  file(WRITE "${TEST_ROOT}/components.json" "${symlink_component_manifest}")
  execute_process(COMMAND "${SBOM_TOOL}" ${arguments} RESULT_VARIABLE symlink_result)
  if(NOT symlink_result EQUAL 0)
    message(FATAL_ERROR "SBOM generation failed for an installed symlink")
  endif()
  file(READ "${output}" symlink_sbom)
  string(JSON symlink_file_count LENGTH "${symlink_sbom}" files)
  if(NOT symlink_file_count EQUAL 3)
    message(FATAL_ERROR "SBOM did not preserve the installed symlink path")
  endif()
endif()
