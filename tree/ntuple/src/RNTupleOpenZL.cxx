/// \file RNTupleOpenZL.cxx
/// \date 2026-12-04

/*************************************************************************
 * Copyright (C) 1995-2026, Rene Brun and Fons Rademakers.               *
 * All rights reserved.                                                  *
 *                                                                       *
 * For the licensing terms see $ROOTSYS/LICENSE.                         *
 * For the list of contributors see $ROOTSYS/README/CREDITS.             *
 *************************************************************************/

#include <ROOT/RColumnElementBase.hxx>
#include <ROOT/RError.hxx>
#include <ROOT/RNTupleOpenZL.hxx>

#include <RZip.h>

#include <algorithm>
#include <fstream>
#include <iterator>

void ROOT::Experimental::ROpenZLCompressorSet::Add(std::string_view key, std::string serialized)
{
   if (key.empty())
      throw ROOT::RException(R__FAIL("empty OpenZL compressor key"));
   char err[512];
   void *compressor = R__createOpenZLCompressor(serialized.data(), serialized.size(), err, sizeof(err));
   if (!compressor) {
      throw ROOT::RException(R__FAIL("cannot use the OpenZL compressor for key '" + std::string(key) + "': " + err));
   }
   REntry entry;
   entry.fSerialized = std::move(serialized);
   entry.fCompressor = std::shared_ptr<void>(compressor, R__freeOpenZLCompressor);
   fEntries[std::string(key)] = std::move(entry);
}

ROOT::Experimental::ROpenZLCompressorSet ROOT::Experimental::ROpenZLCompressorSet::FromDirectory(std::string_view path)
{
   const std::string dir(path);
   const std::string indexPath = dir + "/" + kIndexFileName;
   std::ifstream index(indexPath);
   if (!index)
      throw ROOT::RException(R__FAIL("cannot open the OpenZL compressor index " + indexPath));

   ROpenZLCompressorSet set;
   std::unordered_map<std::string, std::string> byFile; // file -> first key that uses it
   std::string line;
   int lineNo = 0;
   while (std::getline(index, line)) {
      ++lineNo;
      const auto first = line.find_first_not_of(" \t\r");
      if (first == std::string::npos || line[first] == '#')
         continue;
      const auto last = line.find_last_not_of(" \t\r");
      line = line.substr(first, last - first + 1);
      // The file name is the last word; the key is everything before it (keys may hold spaces, file names not).
      const auto sep = line.find_last_of(" \t");
      if (sep == std::string::npos) {
         throw ROOT::RException(
            R__FAIL(indexPath + ":" + std::to_string(lineNo) + ": expected '<key> <file>', got '" + line + "'"));
      }
      const std::string file = line.substr(sep + 1);
      std::string key = line.substr(0, sep);
      key.erase(key.find_last_not_of(" \t") + 1);

      // Several keys may name the same file: it is read and made into a compressor once.
      if (auto it = byFile.find(file); it != byFile.end()) {
         set.fEntries[key] = set.fEntries.at(it->second);
         continue;
      }
      std::ifstream in(dir + "/" + file, std::ios::binary);
      if (!in)
         throw ROOT::RException(R__FAIL("cannot open OpenZL compressor " + dir + "/" + file));
      std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      set.Add(key, std::move(bytes));
      byFile[file] = key;
   }
   return set;
}

std::string ROOT::Experimental::ROpenZLCompressorSet::FindKey(std::string_view qualifiedFieldName,
                                                              std::uint32_t columnIndex,
                                                              ROOT::ENTupleColumnType columnType) const
{
   if (fEntries.empty())
      return {};
   std::string field(qualifiedFieldName);
   const std::string candidates[] = {
      field + "#" + std::to_string(columnIndex), field,
      std::string("type:") + ROOT::Internal::RColumnElementBase::GetColumnTypeName(columnType), "*"};
   for (const auto &key : candidates) {
      if (fEntries.count(key))
         return key;
   }
   return {};
}

const void *ROOT::Experimental::ROpenZLCompressorSet::Find(std::string_view qualifiedFieldName,
                                                           std::uint32_t columnIndex,
                                                           ROOT::ENTupleColumnType columnType) const
{
   const auto key = FindKey(qualifiedFieldName, columnIndex, columnType);
   if (key.empty())
      return nullptr;
   return fEntries.at(key).fCompressor.get();
}

const std::string *ROOT::Experimental::ROpenZLCompressorSet::GetSerialized(std::string_view key) const
{
   auto it = fEntries.find(std::string(key));
   return it == fEntries.end() ? nullptr : &it->second.fSerialized;
}

std::vector<std::string> ROOT::Experimental::ROpenZLCompressorSet::GetKeys() const
{
   std::vector<std::string> keys;
   keys.reserve(fEntries.size());
   for (const auto &[key, _] : fEntries)
      keys.push_back(key);
   std::sort(keys.begin(), keys.end());
   return keys;
}
