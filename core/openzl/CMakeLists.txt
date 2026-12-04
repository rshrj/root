# Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.
# All rights reserved.
#
# For the licensing terms see $ROOTSYS/LICENSE.
# For the list of contributors see $ROOTSYS/README/CREDITS.

############################################################################
# Experimental OpenZL compression (https://openzl.org), built with -Dopenzl=ON.
#
# OpenZL comes from an installation found with find_package(openzl CONFIG)
# (set openzl_DIR or CMAKE_PREFIX_PATH). It goes into its own shared library,
# libROOTOpenZL, which exports only R__zipOpenZL and R__unzipOpenZL: OpenZL
# links its own copies of zstd and lz4, which must not replace ROOT's.
############################################################################

# OpenZL v0.3.0's openzl-config.cmake references zstd::libzstd and LZ4::lz4 (its own static copies, installed
# next to it) without finding them: find them first.
find_package(Threads REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
find_package(openzl CONFIG REQUIRED)

add_library(ROOTOpenZL SHARED src/ZipOpenZL.cxx)
target_include_directories(ROOTOpenZL PRIVATE inc)
target_link_libraries(ROOTOpenZL PRIVATE OpenZL::openzl)
set_target_properties(ROOTOpenZL PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
target_compile_definitions(ROOTOpenZL PRIVATE "R__OPENZL_API=__attribute__((visibility(\"default\")))")
if(NOT APPLE)
  target_link_options(ROOTOpenZL PRIVATE -Wl,--exclude-libs,ALL)
endif()
set_property(GLOBAL APPEND PROPERTY ROOT_EXPORTED_TARGETS ROOTOpenZL)
install(TARGETS ROOTOpenZL EXPORT ${CMAKE_PROJECT_NAME}Exports
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT libraries)

target_link_libraries(Core PRIVATE ROOTOpenZL)
target_include_directories(Core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/inc)

ROOT_ADD_TEST_SUBDIRECTORY(test)
