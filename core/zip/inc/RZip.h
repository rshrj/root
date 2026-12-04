// @(#)root/zip:$Id$
// Author: Sergey Linev   7 July 2014

/*************************************************************************
 * Copyright (C) 1995-2014, Rene Brun and Fons Rademakers.               *
 * All rights reserved.                                                  *
 *                                                                       *
 * For the licensing terms see $ROOTSYS/LICENSE.                         *
 * For the list of contributors see $ROOTSYS/README/CREDITS.             *
 *************************************************************************/
#include "Compression.h"

#include <cassert>
#include <cstddef>
#include <cstdint>

/**
 * These are definitions of various free functions for the C-style compression routines in ROOT.
 */

#ifndef ROOT_RZip
#define ROOT_RZip

namespace ROOT::Internal {

constexpr int kZipHeaderSize = 9; ///< Number of bytes of the ROOT compression block header

} // namespace ROOT::Internal

extern "C" unsigned long R__crc32(unsigned long crc, const unsigned char *buf, unsigned int len);

extern "C" unsigned long R__memcompress(char *tgt, unsigned long tgtsize, const char *src, unsigned long srcsize);

extern "C" void R__zipMultipleAlgorithm(int cxlevel, int *srcsize, const char *src, int *tgtsize, char *tgt, int *irep,
                                        ROOT::RCompressionSetting::EAlgorithm::EValues algorithm);

/// Like R__zipMultipleAlgorithm, with the width in bytes of the values in src (1, 2, 4 or 8; 0 if unknown)
/// and an OpenZL compressor from R__createOpenZLCompressor (nullptr: OpenZL's built-in graphs).
/// Only OpenZL uses them; the other algorithms ignore them.
extern "C" void R__zipMultipleAlgorithmTyped(int cxlevel, int *srcsize, const char *src, int *tgtsize, char *tgt,
                                             int *irep, ROOT::RCompressionSetting::EAlgorithm::EValues algorithm,
                                             int elementWidth, const void *openzlCompressor = nullptr);

/// Makes an OpenZL compressor from a serialized one (for example a .zlc file written by `zli train`), for
/// R__zipMultipleAlgorithmTyped. Returns nullptr if the bytes are not a usable compressor, or if ROOT was built
/// without OpenZL; errBuf (if not null) then holds the reason. Free it with R__freeOpenZLCompressor.
extern "C" void *R__createOpenZLCompressor(const void *serialized, std::size_t size, char *errBuf,
                                           std::size_t errBufSize);
extern "C" void R__freeOpenZLCompressor(void *compressor);

extern "C" ROOT::RCompressionSetting::EAlgorithm::EValues
R__getCompressionAlgorithm(const unsigned char *buf, size_t bufsize);

extern "C" void R__unzip(int *srcsize, const unsigned char *src, int *tgtsize, unsigned char *tgt, int *irep);

extern "C" int R__unzip_header(int *srcsize, const unsigned char *src, int *tgtsize);

enum { kMAXZIPBUF = 0xffffff }; // 16 MB

namespace ROOT::Internal {

/// Number and size of the blocks in which a buffer is compressed.
struct RZipBlocks {
   int fNBlocks = 0;
   int fBlockSize = 0;
};

/// Number of blocks and the size of the blocks in which a buffer of `nbytes` > 0 bytes is compressed.
/// A buffer of up to kMAXZIPBUF bytes is one block. A larger one is cut into the fewest blocks of at most
/// kMAXZIPBUF bytes, all of the same size but the last, which is a little smaller. Full blocks followed by
/// the remainder would end a buffer just above a multiple of kMAXZIPBUF in a block of a few bytes, which cannot
/// be compressed, so that the whole buffer would be stored uncompressed. The block size is a multiple of 8, so
/// that no block cuts a value of 2, 4 or 8 bytes: compressors that read the values (OpenZL) need whole values.
constexpr RZipBlocks GetZipBlocks(int nbytes)
{
   assert(nbytes > 0);
   if (nbytes <= kMAXZIPBUF)
      return RZipBlocks{1, nbytes};
   constexpr std::uint64_t kMaxBlock = kMAXZIPBUF & ~std::uint64_t(7);
   const std::uint64_t nblocks = 1 + (nbytes - 1) / kMaxBlock;
   const std::uint64_t blockSize = ((nbytes + nblocks - 1) / nblocks + 7) & ~std::uint64_t(7);
   return RZipBlocks{static_cast<int>(nblocks), static_cast<int>(blockSize)};
}

} // namespace ROOT::Internal

#endif
