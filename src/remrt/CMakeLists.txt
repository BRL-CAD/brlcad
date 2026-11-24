# remrt / rtsrv — Network-Distributed Ray Tracing
#
# The daemonization logic in rtsrv.c (fork/setpgid/setsid) is guarded
# by HAVE_FORK / HAVE_SETPGID / HAVE_SETSID at the source level, so
# both executables can build on Windows.  Automatic worker launching
# from remrt (add_host via SSH) requires an SSH client to be present
# on the controller machine; manual / passive worker connections work
# on all platforms.

brlcad_addexec(remrt "../rt/opt.c;ihost.c;remrt.c" "liboptical;libdm" ARG_SCHEMA)
target_include_directories(remrt BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(remrt ${M_LIBRARY} ${WINSOCK_LIB})
add_target_deps(remrt dm_plugins)
if(OpenSSL_FOUND OR OPENSSL_FOUND)
  target_compile_definitions(remrt PRIVATE HAVE_PKG_TLS=1)
endif()

brlcad_addexec(rtsrv "../rt/usage.cpp;../rt/view.c;../rt/do.c;../rt/grid.c;../rt/heatgraph.c;../rt/opt.c;../rt/scanline.c;../rt/worker.c;rtsrv.c" "libdm;liboptical;libpkg;libicv" ARG_SCHEMA)
target_include_directories(rtsrv BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_property(TARGET rtsrv APPEND PROPERTY COMPILE_DEFINITIONS "RTSRV")
target_link_libraries(rtsrv ${WINSOCK_LIB})
add_target_deps(rtsrv dm_plugins)
if(OpenSSL_FOUND OR OPENSSL_FOUND)
  target_compile_definitions(rtsrv PRIVATE HAVE_PKG_TLS=1)
endif()

if(BUILD_TESTING)
  brlcad_addexec(remrt_ihost_test "ihost.c;ihost_test.c" "libbu;${WINSOCK_LIB}" TEST)
  target_include_directories(remrt_ihost_test BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  brlcad_add_test(NAME remrt_ihost_resolver COMMAND remrt_ihost_test)
endif()

cmakefiles(
  auth.h
  ihost.c
  ihost.h
  ihost_test.c
  protocol.h
  remrt.c
  rtsrv.c
)
cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
