# Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.
# All rights reserved.
#
# For the licensing terms see $ROOTSYS/LICENSE.
# For the list of contributors see $ROOTSYS/README/CREDITS.

# The test makes OpenZL compressors itself, with the OpenZL library ROOT is built with.
find_package(zstd CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
find_package(openzl CONFIG REQUIRED)
ROOT_ADD_GTEST(ZipOpenZLTest ZipOpenZLTest.cxx LIBRARIES Core OpenZL::openzl)
