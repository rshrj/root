#include "Compression.h"
#include "RZip.h"

#include "gtest/gtest.h"

#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

namespace {

using ROOT::RCompressionSetting;

/// Compresses with OpenZL at the given element width, checks the block header, decompresses through the generic
/// R__unzip (which knows nothing about the width) and returns the compressed size.
int RoundTrip(const std::vector<char> &data, int elementWidth)
{
   int srcSize = data.size();
   int tgtSize = data.size();
   std::vector<char> zipped(tgtSize);
   int zipSize = 0;
   R__zipMultipleAlgorithmTyped(5, &srcSize, data.data(), &tgtSize, zipped.data(), &zipSize,
                                RCompressionSetting::EAlgorithm::kOpenZL, elementWidth);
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
