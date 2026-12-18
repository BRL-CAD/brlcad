brlcad_addexec(cv_kernels kernels.c "libcv;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME cv_kernels COMMAND cv_kernels)
cmakefiles(CMakeLists.txt)
