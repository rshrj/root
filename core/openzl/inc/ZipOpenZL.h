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

#ifndef R__OPENZL_API
#define R__OPENZL_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/// Compresses like the other R__zip* functions. elementWidth is the width in bytes of the values in src
/// (1, 2, 4 or 8), or 0 if unknown: with a width, OpenZL reads src as an array of little-endian numbers
/// of that width, otherwise as bytes.
R__OPENZL_API void
R__zipOpenZL(int cxlevel, int *srcsize, const char *src, int *tgtsize, char *tgt, int *irep, int elementWidth);
R__OPENZL_API void R__unzipOpenZL(int *srcsize, const unsigned char *src, int *tgtsize, unsigned char *tgt, int *irep);

#ifdef __cplusplus
}
#endif

#endif
