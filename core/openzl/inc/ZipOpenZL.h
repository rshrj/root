/*************************************************************************
 * Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.               *
 * All rights reserved.                                                  *
 *                                                                       *
 * For the licensing terms see $ROOTSYS/LICENSE.                         *
 * For the list of contributors see $ROOTSYS/README/CREDITS.             *
 *************************************************************************/

#ifndef ROOT_ZipOpenZL
#define ROOT_ZipOpenZL

// Experimental OpenZL (https://openzl.org) compression, built with -Dopenzl=ON.
//
// Block header: 'O' 'Z' <framing version>, then the usual 3 + 3 bytes of compressed and uncompressed size.
// The payload is one OpenZL frame. OpenZL frames are self-describing: the decompressor needs neither the
// element width nor the graph (trained or not) that wrote the frame.
//
// By default the compressor uses one of two built-in OpenZL graphs (see R__zipOpenZL). Any other graph can be
// used by making a compressor from its serialized form (for example a .zlc file written by `zli train`, or the
// output of ZL_CompressorSerializer_serialize) with R__OpenZLCompressorCreate and passing it to R__zipOpenZL.

#ifndef R__OPENZL_API
#define R__OPENZL_API
#endif

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Makes a compressor from a serialized OpenZL compressor. Returns nullptr if the bytes are not a compressor
/// this library can use (then errBuf, if not null, holds the reason). The graph may only use OpenZL's standard
/// codecs and graphs: custom ones would have to be registered with the compressor, and with every reader.
/// Once made, a compressor is read-only and can be used by several threads at once.
R__OPENZL_API void *R__OpenZLCompressorCreate(const void *serialized, size_t size, char *errBuf, size_t errBufSize);
R__OPENZL_API void R__OpenZLCompressorFree(void *compressor);

/// Compresses like the other R__zip* functions. elementWidth is the width in bytes of the values in src
/// (1, 2, 4 or 8), or 0 if unknown: with a width, OpenZL reads src as an array of little-endian numbers
/// of that width, otherwise as bytes.
///
/// compressor is a compressor from R__OpenZLCompressorCreate, or nullptr for the built-in graphs: OpenZL's
/// numeric Compression Transformer if the width is known, its generic graph otherwise. A compressor gets the input
/// as numbers if the width is known, and as bytes if not, or if it fails on numbers and its graph declares bytes.
/// If the compressor cannot take the input or fails on it, the built-in graph compresses it instead.
R__OPENZL_API void R__zipOpenZL(int cxlevel, int *srcsize, const char *src, int *tgtsize, char *tgt, int *irep,
                                int elementWidth, const void *compressor);
R__OPENZL_API void R__unzipOpenZL(int *srcsize, const unsigned char *src, int *tgtsize, unsigned char *tgt, int *irep);

#ifdef __cplusplus
}
#endif

#endif
