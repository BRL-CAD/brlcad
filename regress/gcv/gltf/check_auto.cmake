# Convert a glTF/GLB copy that has no file extension.  gcv then has to
# identify the format from the file contents.

file(MAKE_DIRECTORY "${TEST_DIR}")
set(noext "${TEST_DIR}/tetra_glb")
set(output "${TEST_DIR}/tetra_glb.g")
file(REMOVE "${output}")
configure_file("${INPUT}" "${noext}" COPYONLY)

execute_process(
  COMMAND "${GCV}" -i "${noext}" -o "${output}"
  RESULT_VARIABLE status
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr
)
if(NOT status STREQUAL "0")
  message(FATAL_ERROR "gcv failed to convert extensionless GLB (${status})\n${stdout}\n${stderr}")
endif()
if(NOT EXISTS "${output}")
  message(FATAL_ERROR "gcv produced no output for extensionless GLB")
endif()
file(SIZE "${output}" out_size)
if(out_size LESS 150)
  message(FATAL_ERROR "extensionless GLB conversion output is too small (${out_size} bytes)")
endif()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
