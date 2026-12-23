include_directories(${DM_INCLUDE_DIRS})

brlcad_addexec(fbserv "fbserv.c;server.c" libdm ARG_SCHEMA)
target_link_libraries(fbserv ${WINSOCK_LIB})
add_target_deps(fbserv dm_plugins)
if(OpenSSL_FOUND OR OPENSSL_FOUND)
  target_compile_definitions(fbserv PRIVATE HAVE_PKG_TLS=1)
endif()

cmakefiles(
  auth.h
  CMakeLists.txt
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
