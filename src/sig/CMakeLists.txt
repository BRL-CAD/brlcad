set(SIG_INCLUDE_DIRS ${BU_INCLUDE_DIRS} ${DM_INCLUDE_DIRS})
list(REMOVE_DUPLICATES SIG_INCLUDE_DIRS)
include_directories(${SIG_INCLUDE_DIRS})

function(sig_add_variants source libraries definition)
  foreach(variant IN LISTS ARGN)
    string(REPLACE "=" ";" fields "${variant}")
    list(GET fields 0 command)
    list(GET fields 1 value)
    brlcad_addexec(${command} ${source} "${libraries}" FOLDER Sig)
    target_compile_definitions(${command} PRIVATE ${definition}=${value})
  endforeach()
endfunction()

sig_add_variants(dauto.c "libcv;libbu;${M_LIBRARY}" SIG_ANALYSIS_KIND
  dauto=SIG_ANALYSIS_AUTOCORRELATION dauto2=SIG_ANALYSIS_CENTER_CLIPPED
  damdf=SIG_ANALYSIS_AMDF dpeak=SIG_ANALYSIS_PEAK)
brlcad_addexec(dconv dconv.c "libcv;libbu" FOLDER Sig)
brlcad_addexec(ddisp ddisp.c libdm FOLDER Sig)
add_target_deps(ddisp dm_plugins)
brlcad_addexec(dfft dfft.c "libcv;libbu;${M_LIBRARY}" FOLDER Sig)
sig_add_variants(dmod.c "libcv;libbu" SIG_MOD_TYPE
  dmod=SIG_MOD_DOUBLE imod=SIG_MOD_SIGNED smod=SIG_MOD_LEGACY_SIGNED umod=SIG_MOD_UNSIGNED)
brlcad_addexec(dsel dsel.c libbu FOLDER Sig)
sig_add_variants(dstats.c "libcv;libbu;${M_LIBRARY}" SIG_STATS_TYPE
  dstats=CV_SAMPLE_DOUBLE istats=CV_SAMPLE_INT16 ustats=CV_SAMPLE_UINT16)
brlcad_addexec(dwin dwin.c "libcv;libbu;${M_LIBRARY}" FOLDER Sig)
brlcad_addexec(ihist ihist.c "libcv;libbu" FOLDER Sig)

cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8
