/// \file ROOT/RNTupleOpenZL.hxx
/// \date 2026-12-04
/// \warning This is part of the experimental OpenZL prototype; the interface may change without notice.

/*************************************************************************
 * Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.               *
 * All rights reserved.                                                  *
 *                                                                       *
 * For the licensing terms see $ROOTSYS/LICENSE.                         *
 * For the list of contributors see $ROOTSYS/README/CREDITS.             *
 *************************************************************************/

#ifndef ROOT_RNTupleOpenZL
#define ROOT_RNTupleOpenZL

#include <ROOT/RNTupleTypes.hxx>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ROOT {
namespace Experimental {

// clang-format off
/**
\class ROOT::Experimental::ROpenZLCompressorSet
\ingroup NTuple
\brief OpenZL compressors that RNTuple uses instead of OpenZL's built-in graphs, chosen per column

With OpenZL compression (settings 6xx), RNTuple compresses each page with OpenZL's built-in graphs. A compressor
set replaces them, column by column, with any OpenZL compressor given in its serialized form: a `.zlc` file trained
with `zli train` or with the RNTuple training tool, or the output of `ZL_CompressorSerializer_serialize()` for a
graph built by hand. Pass the set with RNTupleWriteOptions::SetOpenZLCompressors().

Each compressor is stored under a key. For a column, the most specific key wins:

| Key                                   | Applies to                                                        |
|---------------------------------------|-------------------------------------------------------------------|
| `<qualified field name>#<index>`      | the column with this index of the field, e.g. `Muon_pt._0#0`      |
| `<qualified field name>`              | every column of the field                                         |
| `type:<column type>`                  | every column of this on-disk type, e.g. `type:Real32`, `type:Index64` |
| `*`                                   | every other column                                                |

A column that no key matches uses the built-in graphs. So does a page the compressor fails on, or cannot take
(a compressor trained on numbers gets the page as numbers if its column has plain little-endian values of 1, 2, 4
or 8 bytes, and as bytes otherwise).

Readers need neither the set nor anything else: OpenZL frames describe their own decoding. The graphs may use only
OpenZL's standard codecs and graphs.

The set is read-only once made and can be shared by several writers and threads.
*/
// clang-format on
class ROpenZLCompressorSet {
public:
   /// Name of the index file in a compressor directory, see FromDirectory().
   static constexpr const char *kIndexFileName = "compressors.txt";

   ROpenZLCompressorSet() = default;
   ROpenZLCompressorSet(const ROpenZLCompressorSet &) = default;
   ROpenZLCompressorSet &operator=(const ROpenZLCompressorSet &) = default;
   ROpenZLCompressorSet(ROpenZLCompressorSet &&) = default;
   ROpenZLCompressorSet &operator=(ROpenZLCompressorSet &&) = default;
   ~ROpenZLCompressorSet() = default;

   /// Adds (or replaces) the compressor for a key (see the class documentation). Throws an RException if the bytes
   /// are not a compressor this ROOT can use, or if ROOT was built without OpenZL.
   void Add(std::string_view key, std::string serialized);

   /// Reads a compressor directory: the index file `compressors.txt` holds one line `<key> <file>` per compressor,
   /// with the file name relative to the directory; empty lines and lines starting with `#` are skipped.
   /// The training tool writes such directories. Throws an RException on any error.
   static ROpenZLCompressorSet FromDirectory(std::string_view path);

   /// The compressor to use for a column, as an opaque handle for R__zipMultipleAlgorithmTyped(), or nullptr
   /// for the built-in graphs. columnType is the on-disk type of the column.
   const void *Find(std::string_view qualifiedFieldName, std::uint32_t columnIndex,
                    ROOT::ENTupleColumnType columnType) const;

   /// The key whose compressor Find() returns for the column, or an empty string.
   std::string FindKey(std::string_view qualifiedFieldName, std::uint32_t columnIndex,
                       ROOT::ENTupleColumnType columnType) const;

   /// The serialized compressor of a key, or nullptr if there is no such key.
   const std::string *GetSerialized(std::string_view key) const;

   std::size_t GetSize() const { return fEntries.size(); }
   /// The keys, sorted.
   std::vector<std::string> GetKeys() const;

private:
   struct REntry {
      std::string fSerialized;
      /// Made from fSerialized; shared by the copies of the set.
      std::shared_ptr<void> fCompressor;
   };
   std::unordered_map<std::string, REntry> fEntries;
};

} // namespace Experimental
} // namespace ROOT

#endif
