/*************************************************************************
 * Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.               *
 * All rights reserved.                                                  *
 *                                                                       *
 * For the licensing terms see $ROOTSYS/LICENSE.                         *
 * For the list of contributors see $ROOTSYS/README/CREDITS.             *
 *************************************************************************/

#include "ZipOpenZL.h"

#include "openzl/openzl.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {

constexpr int kHeaderSize = 9;
/// Version of ROOT's framing of an OpenZL frame (byte 2 of the block header).
constexpr unsigned char kFramingVersion = 1;
/// OpenZL wire format version that ROOT writes. It is fixed so that the written bytes do not depend on the
/// OpenZL library ROOT is built with; a reader decodes any version from ZL_MIN_FORMAT_VERSION to
/// ZL_MAX_FORMAT_VERSION of its library. 27 is the newest version of OpenZL v0.3.0 (zl_version.h).
constexpr int kFormatVersion = 27;
static_assert(ZL_MIN_FORMAT_VERSION <= kFormatVersion && kFormatVersion <= ZL_MAX_FORMAT_VERSION,
              "this OpenZL library cannot write the format version ROOT uses");

struct CCtxDeleter {
   void operator()(ZL_CCtx *c) const { ZL_CCtx_free(c); }
};
struct DCtxDeleter {
   void operator()(ZL_DCtx *d) const { ZL_DCtx_free(d); }
};
struct CompressorDeleter {
   void operator()(ZL_Compressor *c) const { ZL_Compressor_free(c); }
};
using CompressorPtr = std::unique_ptr<ZL_Compressor, CompressorDeleter>;

// R__zip has no context argument: one context per thread, reused across calls (ROOT's ZSTD creates one per call).
ZL_CCtx *GetCCtx()
{
   thread_local std::unique_ptr<ZL_CCtx, CCtxDeleter> cctx{ZL_CCtx_create()};
   return cctx.get();
}

ZL_DCtx *GetDCtx()
{
   thread_local std::unique_ptr<ZL_DCtx, DCtxDeleter> dctx{ZL_DCtx_create()};
   return dctx.get();
}

CompressorPtr MakeCompressor(ZL_GraphID graph)
{
   CompressorPtr c{ZL_Compressor_create()};
   if (!c || ZL_isError(ZL_Compressor_selectStartingGraphID(c.get(), graph)))
      return nullptr;
   return c;
}

/// Untyped input (no element width known): OpenZL's generic graph.
const ZL_Compressor *SerialCompressor()
{
   static const CompressorPtr c = MakeCompressor(ZL_GRAPH_COMPRESS_GENERIC);
   return c.get();
}

/// Numeric input: OpenZL's Compression Transformer, which builds a graph for each input at compression time,
/// without training. Compressors are read-only once built, so all threads share them.
const ZL_Compressor *NumericCompressor()
{
   static const CompressorPtr c = MakeCompressor(ZL_GRAPH_TRANSFORMER_NUMERIC);
   return c.get();
}

void WriteHeader(char *tgt, size_t deflateSize, size_t inflateSize)
{
   tgt[0] = 'O';
   tgt[1] = 'Z';
   tgt[2] = kFramingVersion;
   tgt[3] = deflateSize & 0xff;
   tgt[4] = (deflateSize >> 8) & 0xff;
   tgt[5] = (deflateSize >> 16) & 0xff;
   tgt[6] = inflateSize & 0xff;
   tgt[7] = (inflateSize >> 8) & 0xff;
   tgt[8] = (inflateSize >> 16) & 0xff;
}

} // anonymous namespace

void R__zipOpenZL(int cxlevel, int *srcsize, const char *src, int *tgtsize, char *tgt, int *irep, int elementWidth)
{
   *irep = 0;
   if (*tgtsize <= kHeaderSize || *srcsize <= 0)
      return;
   const auto nbytes = static_cast<size_t>(*srcsize);

   const bool numeric = (elementWidth == 1 || elementWidth == 2 || elementWidth == 4 || elementWidth == 8) &&
                        (nbytes % elementWidth == 0);
   const ZL_Compressor *compressor = numeric ? NumericCompressor() : SerialCompressor();
   if (!compressor)
      return;

   ZL_TypedRef *input = numeric ? ZL_TypedRef_createNumeric(src, elementWidth, nbytes / elementWidth)
                                : ZL_TypedRef_createSerial(src, nbytes);
   if (!input)
      return;

   ZL_CCtx *cctx = GetCCtx();
   ZL_Report r = ZL_CCtx_refCompressor(cctx, compressor);
   if (!ZL_isError(r))
      r = ZL_CCtx_setParameter(cctx, ZL_CParam_formatVersion, kFormatVersion);
   if (!ZL_isError(r))
      r = ZL_CCtx_setParameter(cctx, ZL_CParam_compressionLevel, cxlevel);
   if (!ZL_isError(r))
      r = ZL_CCtx_compressTypedRef(cctx, tgt + kHeaderSize, static_cast<size_t>(*tgtsize - kHeaderSize), input);
   ZL_TypedRef_free(input);

   // An error is also how a too small target shows up: the caller then stores the block uncompressed.
   if (ZL_isError(r))
      return;
   const size_t deflateSize = ZL_validResult(r);
   if (deflateSize > 0xffffff)
      return;
   WriteHeader(tgt, deflateSize, nbytes);
   *irep = static_cast<int>(deflateSize + kHeaderSize);
}

void R__unzipOpenZL(int *srcsize, const unsigned char *src, int *tgtsize, unsigned char *tgt, int *irep)
{
   *irep = 0;
   if (*srcsize < kHeaderSize || src[0] != 'O' || src[1] != 'Z') {
      std::fprintf(stderr, "R__unzipOpenZL: not an OpenZL block\n");
      return;
   }
   if (src[2] != kFramingVersion) {
      std::fprintf(stderr, "R__unzipOpenZL: unknown framing version %d (expected %d)\n", src[2], kFramingVersion);
      return;
   }
   // A frame holds one serial or numeric output (numeric when the writer knew the element width). Numeric
   // output needs an aligned target: decompress to an aligned buffer if the caller's one is not.
   const auto capacity = static_cast<size_t>(*tgtsize);
   void *dst = tgt;
   std::unique_ptr<std::uint64_t[]> aligned;
   if (reinterpret_cast<std::uintptr_t>(tgt) % alignof(std::uint64_t) != 0) {
      aligned.reset(new std::uint64_t[(capacity + 7) / 8]);
      dst = aligned.get();
   }
   ZL_DCtx *dctx = GetDCtx();
   ZL_OutputInfo info;
   const ZL_Report r = ZL_DCtx_decompressTyped(dctx, &info, dst, capacity, src + kHeaderSize,
                                               static_cast<size_t>(*srcsize - kHeaderSize));
   if (ZL_isError(r)) {
      std::fprintf(stderr, "R__unzipOpenZL: %s\n", ZL_DCtx_getErrorContextString(dctx, r));
      return;
   }
   if (dst != tgt)
      std::memcpy(tgt, dst, info.decompressedByteSize);
   *irep = static_cast<int>(info.decompressedByteSize);
}
