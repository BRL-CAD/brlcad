brlcad_find_package(LMDB REQUIRED)

if(BRLCAD_ENABLE_BINARY_ATTRIBUTES)
  # If this becomes a default we'll need to bundle libbson to ensure it is
  # available - while it is not on by default, require a system version
  find_package(BSON REQUIRED)
endif(BRLCAD_ENABLE_BINARY_ATTRIBUTES)

# Use configure_file to make copies of the mime input files,
# so CMake will get notified for the need for a re-configure
# if they are edited.
configure_file(${BRLCAD_SOURCE_DIR}/misc/mime.types ${CMAKE_CURRENT_BINARY_DIR}/mime.tmp COPYONLY)
configure_file(${BRLCAD_SOURCE_DIR}/misc/mime_cad.types ${CMAKE_CURRENT_BINARY_DIR}/mime.tmp COPYONLY)
configure_file(${BRLCAD_SOURCE_DIR}/misc/mime_extensions.types ${CMAKE_CURRENT_BINARY_DIR}/mime.tmp COPYONLY)
execute_process(COMMAND ${CMAKE_COMMAND} -E remove ${CMAKE_CURRENT_BINARY_DIR}/mime.tmp)

# Run the generation process
include(${CMAKE_CURRENT_SOURCE_DIR}/mime.cmake)

# We do want to install the mime header
set_source_files_properties("${BU_MIME_TYPES_H_FILE}" PROPERTIES GENERATED TRUE)
build_cfg_hdr("${BU_MIME_TYPES_H_FILE}" ${INCLUDE_DIR}/brlcad/bu)

# brledit - console editor that works on various platforms  - intended to be
# used as a last-resort fallback if there are no other console options present
# in the OS environment.
#
# bu_editor depends on this being present to reliably work, so it has to be a
# dependency of libbu or bu_editor callers may be surprised by an editor
# failure if it hasn't been built yet.
add_subdirectory(brledit)

brlcad_check_library(EXECINFO execinfo backtrace)

set(
  LIBBU_SOURCES
  affinity.c
  argv.c
  avs.c
  b64.c
  backtrace.c
  badmagic.c
  bitv.c
  bomb.c
  booleanize.c
  bu_init.cpp
  cache.cpp
  cmd.c
  color.cpp
  convert.c
  crashreport.c
  ctype.c
  dir.c
  dirent.c
  damlevlim.cpp
  datetime.cpp
  dylib.c
  encode.c
  endian.c
  env.c
  escape.c
  fchmod.cpp
  fgets.c
  file.cpp
  fort.c
  fnmatch.c
  getcwd.c
  gethostname.c
  getopt.c
  glob.c
  globals.c
  hash.c
  heap.cpp
  hist.c
  hook.c
  htond.c
  htonf.c
  interrupt.c
  lex.c
  linebuf.c
  list.c
  log.c
  magic.c
  malloc.c
  mappedfile.c
  ${BU_MIME_C_FILE}
  mread.c
  num.c
  observer.c
  opt.c
  parallel.c
  parallel_cpp11thread.cpp
  parse.c
  path.c
  path_normalize.c
  printb.c
  process.c
  progname.c
  ptbl.c
  realpath.c
  secure_random.c
  semaphore.c
  semaphore_register.cpp
  sha1.c
  simd.c
  sort.c
  sscanf.c
  scan.c
  snooze.cpp
  str.c
  tc.c
  tcllist.c
  tbl.c
  temp.c
  thread.cpp
  units.c
  units_dehumanize.c
  units_humanize.c
  uuid.c
  vers.c
  vfont.c
  vlb.c
  vls.c
  vls_incr.cpp
  vls_vprintf.c
  whereami.c
  whereis.c
  which.c
  xdr.c
)

# Keep libc extension exposure local to the entropy implementation.  Each API
# is enabled only when configure found both its symbol and a header declaration.
set_property(SOURCE secure_random.c APPEND PROPERTY COMPILE_DEFINITIONS
  "$<$<BOOL:${BU_SECURE_RANDOM_USE_DEFAULT_SOURCE}>:_DEFAULT_SOURCE=1>"
  "$<$<BOOL:${BU_SECURE_RANDOM_USE_GETENTROPY}>:BU_SECURE_RANDOM_USE_GETENTROPY>"
  "$<$<BOOL:${BU_SECURE_RANDOM_USE_GETRANDOM}>:BU_SECURE_RANDOM_USE_GETRANDOM>"
  "$<$<BOOL:${BU_SECURE_RANDOM_USE_ARC4RANDOM_BUF}>:BU_SECURE_RANDOM_USE_ARC4RANDOM_BUF>"
)

# Fortified swprintf macros use wchar_t, which newer compilers diagnose as a
# C++ keyword in C mode.  Keep the suppression local to bundled libfort.
if(BRLCAD_WARNINGS OR BRLCAD_ENABLE_STRICT)
  check_c_compiler_flag(-Wc++-keyword HAVE_CXX_KEYWORD_WARNING)
  if(HAVE_CXX_KEYWORD_WARNING)
    set_property(SOURCE fort.c APPEND PROPERTY COMPILE_OPTIONS
      "$<$<COMPILE_LANGUAGE:C>:-Wno-c++-keyword>")
  endif()
endif()

# Probe with the same feature macros used to compile process.c. A libc
# can provide these descriptor APIs while hiding them in strict POSIX mode.
if(HAVE_UNISTD_H)
  include(CheckCSourceCompiles)
  include(CMakePushCheckState)
  set(process_feature_macro _DEFAULT_SOURCE=1)
  cmake_push_check_state(RESET)
  set(CMAKE_REQUIRED_DEFINITIONS "-D${process_feature_macro}")
  check_c_source_compiles(
    "#include <unistd.h>
    int main(void) { (void)closefrom; closefrom(STDERR_FILENO + 1); return 0; }"
    BU_PROCESS_USE_CLOSEFROM
  )
  if(HAVE_SYS_SYSCALL_H)
    check_c_source_compiles(
      "#include <unistd.h>
      #include <sys/syscall.h>
      int main(void) {
        unsigned int fd = STDERR_FILENO + 1;
        (void)syscall;
        return syscall(SYS_close_range, fd, fd, 0) < 0;
      }"
      BU_PROCESS_HAVE_CLOSE_RANGE_SYSCALL
    )
  endif()
  cmake_pop_check_state()
  set_property(SOURCE process.c APPEND PROPERTY COMPILE_DEFINITIONS
    ${process_feature_macro}
    "$<$<BOOL:${BU_PROCESS_USE_CLOSEFROM}>:BU_PROCESS_HAVE_CLOSEFROM>"
    "$<$<BOOL:${BU_PROCESS_HAVE_CLOSE_RANGE_SYSCALL}>:BU_PROCESS_HAVE_CLOSE_RANGE_SYSCALL>"
  )
endif()

# bitv is C only - keep it that way even when we are compiling
# the rest of the sources as C++
set_source_files_properties(bitv.c PROPERTIES NO_CXX_COMPILE TRUE)

# UUID static arrays use C99 array-parameter syntax, which is not
# valid C++. bu/uuid.h is thus C only - flag the two libbu files
# that use it accordingly.
set_source_files_properties(uuid.c PROPERTIES NO_CXX_COMPILE TRUE)
set_source_files_properties(vls.c PROPERTIES NO_CXX_COMPILE TRUE)

# Note - libbu_deps is defined by ${BRLCAD_SOURCE_DIR}/src/source_dirs.cmake
set(
  BU_PRIVATE_LIBS
  ${Foundation_LIBRARIES}
  Threads::Threads
  ${libbu_deps}
  ${DL_LIBRARY}
  ${WINSOCK_LIB}
  ${PSAPI_LIB}
  ${BSON_LIBRARIES}
  LMDB::LMDB
  ${UUID_LIBRARIES}
  ${EXECINFO_LIBRARY}
  ${M_LIBRARY}
)
if(WIN32)
  list(APPEND BU_PRIVATE_LIBS bcrypt)
endif()
if(HAVE_SOLARIS_THREADS AND NOT HAVE_PTHREAD_H AND SOLARIS_THREAD_LIBRARY)
  list(APPEND BU_PRIVATE_LIBS ${SOLARIS_THREAD_LIBRARY})
endif()

# Include directories needed by libbu users
set(BU_INCLUDE_DIRS ${BRLCAD_BINARY_DIR}/include ${BRLCAD_SOURCE_DIR}/include)

# locally used but not needed by users of the library
set(BU_LOCAL_INCLUDE_DIRS ${BSON_INCLUDE_DIR} ${LMDB_INCLUDE_DIR} ${UUID_INCLUDE_DIR})

brlcad_addlib(libbu "${LIBBU_SOURCES}" "${BU_INCLUDE_DIRS}" "${BU_LOCAL_INCLUDE_DIRS}"
  PRIVATE_LIBS ${BU_PRIVATE_LIBS}
  UNITY_BUILD_SKIP
  backtrace.c
  bu_init.cpp
  crashreport.c
  dylib.c
  globals.c
  parallel.c
  progname.c
  semaphore.c
  semaphore_register.cpp
  tc.c
  thread.cpp
  whereami.c
  whereis.c
)
set_target_properties(libbu PROPERTIES VERSION 20.0.1 SOVERSION 20)

set(bu_atgts)
set(bu_targets libbu-obj libbu-brlcad-obj libbu libbu-static)
foreach(bt ${bu_targets})
  if(TARGET ${bt})
    list(APPEND bu_atgts ${bt})
    # libbu depends on brledit
    add_dependencies(${bt} brledit)
  endif()
endforeach()

foreach(bt ${bu_atgts})
  # LIBBU is where we record some information about the OS environment
  target_compile_definitions(${bt} PRIVATE BRLCAD_ROOT=\"${CMAKE_INSTALL_PREFIX}\")
  target_compile_definitions(${bt} PRIVATE EXECUTABLE_SUFFIX=\"${CMAKE_EXECUTABLE_SUFFIX}\")
  target_compile_definitions(${bt} PRIVATE SHARED_LIBRARY_SUFFIX=\"${CMAKE_SHARED_LIBRARY_SUFFIX}\")
  target_compile_definitions(${bt} PRIVATE SIZEOF_VOID_P=${CMAKE_SIZEOF_VOID_P})

  # Define the various relative paths for bu_dir
  include(Path_Setup)
  target_compile_definitions(${bt} PRIVATE BRLCAD_BIN_DIR=\"${BIN_DIR}\")
  target_compile_definitions(${bt} PRIVATE BRLCAD_LIB_DIR=\"${LIB_DIR}\")
  target_compile_definitions(${bt} PRIVATE BRLCAD_LIBEXEC_DIR=\"${LIBEXEC_DIR}\")
  target_compile_definitions(${bt} PRIVATE BRLCAD_INCLUDE_DIR=\"${INCLUDE_DIR}\")
  target_compile_definitions(${bt} PRIVATE BRLCAD_DATA_DIR=\"${DATA_DIR}\")
  target_compile_definitions(${bt} PRIVATE BRLCAD_DOC_DIR=\"${DOC_DIR}\")
  target_compile_definitions(${bt} PRIVATE BRLCAD_MAN_DIR=\"${MAN_DIR}\")
endforeach(bt ${bu_atgts})

# With newer GCC, our bitv structure triggers a compiler
# warning about writing 1 byte into a region of size 0.
if(${BRLCAD_OPTIMIZED} MATCHES "ON")
  check_c_compiler_flag(-Wno-stringop-overflow HAVE_NO_STRINGOP_OVERFLOW)
  if(HAVE_NO_STRINGOP_OVERFLOW)
    foreach(bt ${bu_atgts})
      target_link_options(${bt} PRIVATE -Wno-stringop-overflow)
    endforeach()
  endif(HAVE_NO_STRINGOP_OVERFLOW)
endif(${BRLCAD_OPTIMIZED} MATCHES "ON")

brlcad_adddata(fix.6r vfont)
brlcad_adddata(nonie.r.12 vfont)

add_subdirectory(tests)

set(
  bu_ignore_files
  CMakeLists.txt
  bitv.h
  bu_plugin.h
  charclass.h
  date.h
  fort.h
  json.hpp
  mime.cmake
  parallel.h
  parallel_cpp11thread.cpp
  process_private.h
  sha1.h
  vfont.h
  vls_vprintf.h
  TODO.binary_attributes
  uce-dirent.h
  whereami.h
  xxhash.h
)
cmakefiles(${bu_ignore_files})

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
