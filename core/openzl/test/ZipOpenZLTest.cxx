#include "Compression.h"
#include "RZip.h"

#include "gtest/gtest.h"

#include "openzl/openzl.h"
#include "openzl/codecs/zl_field_lz.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

using ROOT::RCompressionSetting;

/// Compresses with OpenZL at the given element width (and with the given compressor, nullptr for the built-in
/// graphs), checks the block header, decompresses through the generic R__unzip (which knows nothing about the width
/// or the compressor) and returns the compressed size. The target buffer has room for slack bytes more than the input.
int RoundTrip(const std::vector<char> &data, int elementWidth, const void *compressor = nullptr, int slack = 0)
{
   int srcSize = data.size();
   int tgtSize = data.size() + slack;
   std::vector<char> zipped(tgtSize);
   int zipSize = 0;
   R__zipMultipleAlgorithmTyped(5, &srcSize, data.data(), &tgtSize, zipped.data(), &zipSize,
                                RCompressionSetting::EAlgorithm::kOpenZL, elementWidth, compressor);
   if (zipSize == 0)
      return 0; // does not shrink: the caller stores it uncompressed
   EXPECT_EQ(RCompressionSetting::EAlgorithm::kOpenZL,
             R__getCompressionAlgorithm(reinterpret_cast<unsigned char *>(zipped.data()), zipSize));

   std::vector<unsigned char> unzipped(data.size());
   int unzipSrc = zipSize;
   int unzipTgt = unzipped.size();
   int unzipSize = 0;
   R__unzip(&unzipSrc, reinterpret_cast<unsigned char *>(zipped.data()), &unzipTgt, unzipped.data(), &unzipSize);
   EXPECT_EQ(static_cast<int>(data.size()), unzipSize);
   EXPECT_EQ(0, std::memcmp(data.data(), unzipped.data(), data.size()));
   return zipSize;
}

template <typename T>
std::vector<char> AsBytes(const std::vector<T> &v)
{
   std::vector<char> b(v.size() * sizeof(T));
   std::memcpy(b.data(), v.data(), b.size());
   return b;
}

/// A compressor whose starting graph is `graph`, serialized like a .zlc file.
std::string SerializedCompressor(ZL_GraphID graph)
{
   ZL_Compressor *compressor = ZL_Compressor_create();
   EXPECT_FALSE(ZL_isError(ZL_Compressor_setParameter(compressor, ZL_CParam_formatVersion, ZL_MAX_FORMAT_VERSION)));
   EXPECT_FALSE(ZL_isError(ZL_Compressor_selectStartingGraphID(compressor, graph)));
   ZL_CompressorSerializer *serializer = ZL_CompressorSerializer_create();
   void *dst = nullptr;
   size_t dstSize = 0;
   EXPECT_FALSE(ZL_isError(ZL_CompressorSerializer_serialize(serializer, compressor, &dst, &dstSize)));
   std::string bytes(static_cast<const char *>(dst), dstSize);
   ZL_CompressorSerializer_free(serializer);
   ZL_Compressor_free(compressor);
   return bytes;
}

struct CompressorDeleter {
   void operator()(void *c) const { R__freeOpenZLCompressor(c); }
};
using CompressorPtr = std::unique_ptr<void, CompressorDeleter>;

CompressorPtr MakeCompressor(const std::string &bytes)
{
   char err[256];
   CompressorPtr c{R__createOpenZLCompressor(bytes.data(), bytes.size(), err, sizeof(err))};
   EXPECT_TRUE(c) << err;
   return c;
}

std::vector<char> SmoothAdc()
{
   std::mt19937 gen(3);
   std::normal_distribution<double> noise(3000., 20.);
   std::vector<std::uint16_t> adc(20000);
   for (auto &a : adc)
      a = static_cast<std::uint16_t>(noise(gen));
   return AsBytes(adc);
}

} // anonymous namespace

TEST(ZipOpenZL, AlgorithmName)
{
   EXPECT_EQ("OpenZL", RCompressionSetting::AlgorithmToString(RCompressionSetting::EAlgorithm::kOpenZL));
   EXPECT_EQ(RCompressionSetting::EAlgorithm::kOpenZL, RCompressionSetting::AlgorithmFromCompressionSettings(605));
}

TEST(ZipOpenZL, AllWidths)
{
   std::mt19937 gen(42);
   std::vector<std::uint16_t> adc(50000);
   std::normal_distribution<double> noise(3000., 20.);
   for (auto &a : adc)
      a = static_cast<std::uint16_t>(noise(gen));
   std::vector<std::uint32_t> ids(50000);
   for (std::size_t i = 0; i < ids.size(); ++i)
      ids[i] = 0x10000000u + 4 * i + (gen() % 4);
   std::vector<float> energies(50000);
   std::exponential_distribution<float> spectrum(0.5f);
   for (auto &e : energies)
      e = spectrum(gen);
   std::vector<std::uint64_t> offsets(50000);
   for (std::size_t i = 1; i < offsets.size(); ++i)
      offsets[i] = offsets[i - 1] + gen() % 40;
   std::vector<std::uint8_t> flags(50000);
   for (auto &f : flags)
      f = (gen() % 10 == 0);

   for (const auto &[bytes, width] : {std::pair{AsBytes(flags), 1}, std::pair{AsBytes(adc), 2},
                                      std::pair{AsBytes(ids), 4}, std::pair{AsBytes(energies), 4},
                                      std::pair{AsBytes(offsets), 8}}) {
      const int typed = RoundTrip(bytes, width);
      const int untyped = RoundTrip(bytes, 0);
      EXPECT_GT(typed, 0) << "width " << width;
      EXPECT_GT(untyped, 0) << "width " << width;
      std::cout << "width " << width << ": " << bytes.size() << " -> typed " << typed << ", untyped " << untyped
                << " bytes\n";
   }
}

TEST(ZipOpenZL, WidthNotDividingSize)
{
   std::vector<char> data(1001, 'a');
   EXPECT_GT(RoundTrip(data, 4), 0); // falls back to bytes
}

TEST(ZipOpenZL, Incompressible)
{
   std::mt19937 gen(7);
   std::vector<char> data(4096);
   for (auto &c : data)
      c = static_cast<char>(gen());
   EXPECT_EQ(0, RoundTrip(data, 0));
   EXPECT_EQ(0, RoundTrip(data, 4));
}

TEST(ZipOpenZL, CustomCompressorIsUsed)
{
   // A "store" graph is easy to recognise: its output is larger than its input.
   auto store = MakeCompressor(SerializedCompressor(ZL_GRAPH_STORE));
   ASSERT_TRUE(store);
   const auto data = SmoothAdc();
   const int builtin = RoundTrip(data, 2);
   const int stored = RoundTrip(data, 2, store.get(), 1024);
   EXPECT_GT(builtin, 0);
   EXPECT_GT(stored, static_cast<int>(data.size()));
   // Bytes as well as numbers
   EXPECT_GT(RoundTrip(data, 0, store.get(), 1024), static_cast<int>(data.size()));
}

TEST(ZipOpenZL, CustomCompressorFallsBack)
{
   auto store = MakeCompressor(SerializedCompressor(ZL_GRAPH_STORE));
   ASSERT_TRUE(store);
   const auto data = SmoothAdc();
   // Without room for the stored frame the compressor fails, and the built-in graph takes over.
   EXPECT_EQ(RoundTrip(data, 2), RoundTrip(data, 2, store.get()));

   // A graph that takes only numbers gets the built-in graph for bytes.
   auto fieldLz = MakeCompressor(SerializedCompressor(ZL_GRAPH_FIELD_LZ));
   ASSERT_TRUE(fieldLz);
   EXPECT_GT(RoundTrip(data, 2, fieldLz.get()), 0);
   EXPECT_EQ(RoundTrip(data, 0), RoundTrip(data, 0, fieldLz.get()));
}

TEST(ZipOpenZL, BadCompressor)
{
   const std::string garbage = "not a compressor";
   char err[256] = "";
   EXPECT_EQ(nullptr, R__createOpenZLCompressor(garbage.data(), garbage.size(), err, sizeof(err)));
   EXPECT_STRNE("", err);
   R__freeOpenZLCompressor(nullptr);
}
