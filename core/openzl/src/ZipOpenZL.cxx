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
#include <new>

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

/// A compressor made by R__OpenZLCompressorCreate, with the input types its starting graph declares.
struct RCompressor {
   CompressorPtr fCompressor;
   bool fTakesSerial = false;
};

struct DeserializerDeleter {
   void operator()(ZL_CompressorDeserializer *d) const { ZL_CompressorDeserializer_free(d); }
};

void WriteError(char *errBuf, size_t errBufSize, const char *msg)
{
   if (errBuf && errBufSize > 0)
      std::snprintf(errBuf, errBufSize, "%s", msg);
}

/// Compresses input with compressor into dst; returns the compressed size, or 0 on any error.
size_t Compress(const ZL_Compressor *compressor, int cxlevel, const ZL_TypedRef *input, char *dst, size_t capacity)
{
   ZL_CCtx *cctx = GetCCtx();
   ZL_Report r = ZL_CCtx_refCompressor(cctx, compressor);
   if (!ZL_isError(r))
      r = ZL_CCtx_setParameter(cctx, ZL_CParam_formatVersion, kFormatVersion);
   if (!ZL_isError(r))
      r = ZL_CCtx_setParameter(cctx, ZL_CParam_compressionLevel, cxlevel);
   if (!ZL_isError(r))
      r = ZL_CCtx_compressTypedRef(cctx, dst, capacity, input);
   return ZL_isError(r) ? 0 : ZL_validResult(r);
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

void *R__OpenZLCompressorCreate(const void *serialized, size_t size, char *errBuf, size_t errBufSize)
{
   WriteError(errBuf, errBufSize, "");
   auto compressor = std::unique_ptr<RCompressor>(new (std::nothrow) RCompressor);
   std::unique_ptr<ZL_CompressorDeserializer, DeserializerDeleter> deserializer{ZL_CompressorDeserializer_create()};
   if (!compressor || !deserializer || !serialized) {
      WriteError(errBuf, errBufSize, "cannot allocate an OpenZL compressor");
      return nullptr;
   }
   compressor->fCompressor.reset(ZL_Compressor_create());
   if (!compressor->fCompressor) {
      WriteError(errBuf, errBufSize, "cannot allocate an OpenZL compressor");
      return nullptr;
   }
   const ZL_Report r = ZL_CompressorDeserializer_deserialize(deserializer.get(), compressor->fCompressor.get(),
                                                             serialized, size, nullptr, 0);
   if (ZL_isError(r)) {
      WriteError(errBuf, errBufSize, ZL_CompressorDeserializer_getErrorContextString(deserializer.get(), r));
      return nullptr;
   }
   ZL_GraphID start;
   if (!ZL_Compressor_getStartingGraphID(compressor->fCompressor.get(), &start)) {
      WriteError(errBuf, errBufSize, "the serialized compressor has no starting graph");
      return nullptr;
   }
   // Trained graphs may declare numbers, fixed-size records (struct) or bytes; OpenZL also passes numbers to a graph
   // that declares records. Only the declared bytes matter here: see R__zipOpenZL.
   const ZL_Type mask = ZL_Compressor_Graph_getInput0Mask(compressor->fCompressor.get(), start);
   if (mask == 0) {
      WriteError(errBuf, errBufSize, "the compressor's starting graph accepts no input");
      return nullptr;
   }
   compressor->fTakesSerial = (mask & ZL_Type_serial) != 0;
   return compressor.release();
}

void R__OpenZLCompressorFree(void *compressor)
{
   delete static_cast<RCompressor *>(compressor);
}

void R__zipOpenZL(int cxlevel, int *srcsize, const char *src, int *tgtsize, char *tgt, int *irep, int elementWidth,
                  const void *compressor)
{
   *irep = 0;
   if (*tgtsize <= kHeaderSize || *srcsize <= 0)
      return;
   const auto nbytes = static_cast<size_t>(*srcsize);
   const auto capacity = static_cast<size_t>(*tgtsize - kHeaderSize);
   char *dst = tgt + kHeaderSize;

   const bool numeric = (elementWidth == 1 || elementWidth == 2 || elementWidth == 4 || elementWidth == 8) &&
                        (nbytes % elementWidth == 0);
   using TypedRefPtr = std::unique_ptr<ZL_TypedRef, decltype(&ZL_TypedRef_free)>;
   auto makeInput = [&](bool asNumeric) {
      return TypedRefPtr(asNumeric ? ZL_TypedRef_createNumeric(src, elementWidth, nbytes / elementWidth)
                                   : ZL_TypedRef_createSerial(src, nbytes),
                         &ZL_TypedRef_free);
   };

   // An error is also how a too small target shows up: the caller then stores the block uncompressed.
   size_t deflateSize = 0;
   if (const auto *custom = static_cast<const RCompressor *>(compressor)) {
      // Numbers if the width is known, then bytes if the graph declares bytes (as do those trained by `zli train`
      // with its numeric profiles)
      if (numeric) {
         if (auto input = makeInput(true))
            deflateSize = Compress(custom->fCompressor.get(), cxlevel, input.get(), dst, capacity);
      }
      if (deflateSize == 0 && (custom->fTakesSerial || !numeric)) {
         if (auto input = makeInput(false))
            deflateSize = Compress(custom->fCompressor.get(), cxlevel, input.get(), dst, capacity);
      }
   }
   if (deflateSize == 0) {
      const ZL_Compressor *builtin = numeric ? NumericCompressor() : SerialCompressor();
      auto input = makeInput(numeric);
      if (!builtin || !input)
         return;
      deflateSize = Compress(builtin, cxlevel, input.get(), dst, capacity);
   }
   if (deflateSize == 0 || deflateSize > 0xffffff)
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
