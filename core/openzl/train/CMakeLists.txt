# Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.
# All rights reserved.
#
# For the licensing terms see $ROOTSYS/LICENSE.
# For the list of contributors see $ROOTSYS/README/CREDITS.

############################################################################
# rntuple-openzl-train (experimental OpenZL prototype): learns OpenZL compressors
# for the columns of an RNTuple. A standalone project, not part of the ROOT build:
# OpenZL's training code is not part of its installed library, so it is built
# here from the OpenZL sources.
#
#   cmake -S core/openzl/train -B train-build -DOPENZL_SOURCE_DIR=/path/to/openzl \
#         -DCMAKE_PREFIX_PATH=/path/to/root-built-with-openzl
#   cmake --build train-build
############################################################################

cmake_minimum_required(VERSION 3.20)
project(rntuple_openzl_train C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(ROOT REQUIRED COMPONENTS ROOTNTuple)

set(OPENZL_SOURCE_DIR "" CACHE PATH "OpenZL source tree (the version ROOT is built with)")
if(NOT EXISTS "${OPENZL_SOURCE_DIR}/tools/training/train.h")
  message(FATAL_ERROR "set OPENZL_SOURCE_DIR to an OpenZL source tree")
endif()
# The CLI switches on OpenZL's training tools; training needs introspection.
set(OPENZL_ALLOW_INTROSPECTION ON CACHE BOOL "" FORCE)
set(OPENZL_BUILD_CLI ON CACHE BOOL "" FORCE)
set(OPENZL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(OPENZL_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(OPENZL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(OPENZL_BUILD_PYTHON_EXT OFF CACHE BOOL "" FORCE)
set(OPENZL_INSTALL OFF CACHE BOOL "" FORCE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(${OPENZL_SOURCE_DIR} openzl EXCLUDE_FROM_ALL)

add_executable(rntuple-openzl-train rntuple_openzl_train.cxx)
target_link_libraries(rntuple-openzl-train PRIVATE ROOT::ROOTNTuple tools_training)
