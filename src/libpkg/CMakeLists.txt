set(LIBPKG_SOURCES pkg.c pkg_tls.c pkg_transport.cpp vers.c)

# Note - libpkg_deps is defined by ${BRLCAD_SOURCE_DIR}/src/source_dirs.cmake
set(PKG_LIBS
  ${libpkg_deps}
  ${WINSOCK_LIB}
  )
if(WIN32)
  list(APPEND PKG_LIBS advapi32)
endif()
if(OpenSSL_FOUND OR OPENSSL_FOUND)
  list(APPEND PKG_LIBS OpenSSL::SSL OpenSSL::Crypto)
endif()

brlcad_addlib(libpkg "${LIBPKG_SOURCES}" "" ""
  PRIVATE_LIBS ${PKG_LIBS}
)
set_target_properties(libpkg PROPERTIES VERSION 21.0.0 SOVERSION 21)

if(OpenSSL_FOUND OR OPENSSL_FOUND)
  target_compile_definitions(libpkg PRIVATE HAVE_OPENSSL_SSL_H=1)
  if(TARGET libpkg-obj)
    target_compile_definitions(libpkg-obj PRIVATE HAVE_OPENSSL_SSL_H=1)
  endif()
  if(TARGET libpkg-brlcad-obj)
    target_compile_definitions(libpkg-brlcad-obj PRIVATE HAVE_OPENSSL_SSL_H=1)
    brlcad_register_aggregate_link_libs(OpenSSL::SSL OpenSSL::Crypto)
  endif()
endif()

brlcad_adddata(tpkg.c sample_applications)
if (TARGET libbu)
  brlcad_addexec(tpkg tpkg.c "libbu;libpkg" TEST)
endif()

add_subdirectory(example)
add_subdirectory(example_qt)
cmakefiles(
  CMakeLists.txt
  libpkg_architecture.adoc
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
