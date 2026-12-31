file(MAKE_DIRECTORY "${WORK}")
foreach(topology triangles quad)
  set(input "${WORK}/${topology}.blend")
  set(output "${WORK}/${topology}.g")
  set(options)
  if(topology STREQUAL "quad")
    set(options --quad)
  endif()
  execute_process(COMMAND "${FIXTURE}" "${input}" ${options}
    COMMAND_ERROR_IS_FATAL ANY)
  file(REMOVE "${output}")
  execute_process(COMMAND "${GCV}" -i "${input}" -o "${output}"
    COMMAND_ERROR_IS_FATAL ANY)
  execute_process(COMMAND "${FIXTURE}" --check-${topology} "${output}"
    COMMAND_ERROR_IS_FATAL ANY)
endforeach()
