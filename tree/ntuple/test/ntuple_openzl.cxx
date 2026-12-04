#include "ntuple_test.hxx"

#include <ROOT/RNTupleOpenZL.hxx>

#include "openzl/openzl.h"

#include <filesystem>
#include <fstream>
#include <random>

namespace {

ROOT::ENTupleColumnType ColumnType(const ROOT::RNTupleDescriptor &desc, std::string_view fieldName)
{
   const auto &ids = desc.GetFieldDescriptor(desc.FindFieldId(fieldName)).GetLogicalColumnIds();
   return desc.GetColumnDescriptor(ids.at(0)).GetType();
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

/// Bytes on storage and uncompressed bytes of the first column of a field, over all clusters.
std::pair<std::uint64_t, std::uint64_t> ColumnBytes(const std::string &path, std::string_view fieldName)
{
   auto source = ROOT::Internal::RPageSource::Create("ntpl", path);
   source->Attach();
   source->LoadAllPageLists();
   const auto desc = source->GetSharedDescriptorGuard();
   const auto &ids = desc->GetFieldDescriptor(desc->FindFieldId(fieldName)).GetLogicalColumnIds();
   const auto &column = desc->GetColumnDescriptor(ids.at(0));
   const auto element = ROOT::Internal::RColumnElementBase::Generate(column);
   std::uint64_t onStorage = 0, unzipped = 0;
   for (const auto &cluster : desc->GetClusterIterable()) {
      for (const auto &page : cluster.GetPageRange(column.GetPhysicalId()).GetPageInfos()) {
         onStorage += page.GetLocator().GetNBytesOnStorage();
         unzipped += element->GetPackedSize(page.GetNElements());
      }
   }
   return {onStorage, unzipped};
}

constexpr int kSetEntries = 20000;

/// Writes "adc" (std::uint16_t), "energy" (float) and "hits" (std::vector<std::uint32_t>).
void WriteSample(const std::string &path, const RNTupleWriteOptions &options)
{
   auto model = RNTupleModel::Create();
   auto adc = model->MakeField<std::uint16_t>("adc");
   auto energy = model->MakeField<float>("energy");
   auto hits = model->MakeField<std::vector<std::uint32_t>>("hits");
   auto writer = RNTupleWriter::Recreate(std::move(model), "ntpl", path, options);
   std::mt19937 g(5);
   for (int i = 0; i < kSetEntries; ++i) {
      *adc = 3000 + (g() % 64);
      *energy = 0.5f * (g() % 1000);
      hits->assign(g() % 4, 0x10000000u + i);
      writer->Fill();
   }
}

void CheckSample(const std::string &path)
{
   auto reader = RNTupleReader::Open("ntpl", path);
   ASSERT_EQ(kSetEntries, reader->GetNEntries());
   auto adc = reader->GetView<std::uint16_t>("adc");
   auto energy = reader->GetView<float>("energy");
   auto hits = reader->GetView<std::vector<std::uint32_t>>("hits");
   std::mt19937 g(5);
   for (int i = 0; i < kSetEntries; ++i) {
      ASSERT_EQ(3000 + (g() % 64), adc(i));
      ASSERT_EQ(0.5f * (g() % 1000), energy(i));
      ASSERT_EQ(std::vector<std::uint32_t>(g() % 4, 0x10000000u + i), hits(i));
   }
}

} // anonymous namespace

TEST(RNTupleOpenZL, ElementWidth)
{
   using ROOT::Internal::GetCompressionElementWidth;
   using ROOT::Internal::RColumnElementBase;
   EXPECT_EQ(4, GetCompressionElementWidth(*RColumnElementBase::Generate<float>(ROOT::ENTupleColumnType::kReal32)));
   EXPECT_EQ(2,
             GetCompressionElementWidth(*RColumnElementBase::Generate<std::uint16_t>(ROOT::ENTupleColumnType::kUInt16)));
   EXPECT_EQ(8, GetCompressionElementWidth(
                   *RColumnElementBase::Generate<ROOT::Internal::RColumnIndex>(ROOT::ENTupleColumnType::kIndex64)));
   // Byte-split and bit-packed pages are not arrays of numbers
   EXPECT_EQ(0,
             GetCompressionElementWidth(*RColumnElementBase::Generate<float>(ROOT::ENTupleColumnType::kSplitReal32)));
   EXPECT_EQ(0, GetCompressionElementWidth(*RColumnElementBase::Generate<bool>(ROOT::ENTupleColumnType::kBit)));
}

TEST(RNTupleOpenZL, WriteRead)
{
   FileRaii fileGuard("test_ntuple_openzl_write_read.root");

   std::mt19937 gen(1);
   std::normal_distribution<float> noise(10.f, 2.f);
   constexpr int kEntries = 20000;
   {
      auto model = RNTupleModel::Create();
      auto adc = model->MakeField<std::uint16_t>("adc");
      auto energy = model->MakeField<float>("energy");
      auto hits = model->MakeField<std::vector<std::uint32_t>>("hits");
      auto writeOptions = RNTupleWriteOptions();
      writeOptions.SetCompression(ROOT::RCompressionSetting::EAlgorithm::kOpenZL, 5);
      auto writer = RNTupleWriter::Recreate(std::move(model), "ntpl", fileGuard.GetPath(), writeOptions);
      std::mt19937 g(1);
      for (int i = 0; i < kEntries; ++i) {
         *adc = 3000 + (g() % 64);
         *energy = noise(gen);
         hits->clear();
         const unsigned nHits = g() % 8;
         for (unsigned j = 0; j < nHits; ++j)
            hits->push_back(0x10000000u + 16 * i + j);
         writer->Fill();
      }
   }

   // Reading needs nothing beyond the file: OpenZL frames carry their own graph.
   auto reader = RNTupleReader::Open("ntpl", fileGuard.GetPath());
   ASSERT_EQ(kEntries, reader->GetNEntries());
   const auto &desc = reader->GetDescriptor();
   // With OpenZL, RNTuple writes plain columns, as without compression
   EXPECT_EQ(ROOT::ENTupleColumnType::kReal32, ColumnType(desc, "energy"));
   EXPECT_EQ(ROOT::ENTupleColumnType::kUInt16, ColumnType(desc, "adc"));
   EXPECT_EQ(ROOT::ENTupleColumnType::kIndex64, ColumnType(desc, "hits"));

   auto adc = reader->GetView<std::uint16_t>("adc");
   auto energy = reader->GetView<float>("energy");
   auto hits = reader->GetView<std::vector<std::uint32_t>>("hits");
   std::mt19937 g(1);
   std::mt19937 gen2(1);
   std::normal_distribution<float> noise2(10.f, 2.f);
   for (int i = 0; i < kEntries; ++i) {
      EXPECT_EQ(3000 + (g() % 64), adc(i));
      EXPECT_EQ(noise2(gen2), energy(i));
      std::vector<std::uint32_t> expected;
      const unsigned nHits = g() % 8;
      for (unsigned j = 0; j < nHits; ++j)
         expected.push_back(0x10000000u + 16 * i + j);
      EXPECT_EQ(expected, hits(i));
   }
   // Cluster details are loaded once the entries are read
   EXPECT_EQ(605u, *reader->GetDescriptor().GetClusterDescriptor(0).GetColumnRange(0).GetCompressionSettings());
}

TEST(RNTupleOpenZL, CompressorSetKeys)
{
   using ROOT::ENTupleColumnType;
   const auto store = SerializedCompressor(ZL_GRAPH_STORE);
   ROOT::Experimental::ROpenZLCompressorSet set;
   EXPECT_EQ(nullptr, set.Find("energy", 0, ENTupleColumnType::kReal32));
   for (const char *key : {"energy", "hits#0", "type:Real32", "*"})
      set.Add(key, store);
   EXPECT_EQ(4u, set.GetSize());
   EXPECT_EQ((std::vector<std::string>{"*", "energy", "hits#0", "type:Real32"}), set.GetKeys());
   EXPECT_EQ("energy", set.FindKey("energy", 0, ENTupleColumnType::kReal32));
   EXPECT_EQ("type:Real32", set.FindKey("pt", 0, ENTupleColumnType::kReal32));
   EXPECT_EQ("hits#0", set.FindKey("hits", 0, ENTupleColumnType::kIndex64));
   EXPECT_EQ("*", set.FindKey("hits._0", 0, ENTupleColumnType::kUInt32));
   EXPECT_NE(nullptr, set.Find("pt", 0, ENTupleColumnType::kReal32));
   EXPECT_EQ(store, *set.GetSerialized("energy"));
   EXPECT_EQ(nullptr, set.GetSerialized("nothing"));

   EXPECT_THROW(set.Add("bad", "not a compressor"), ROOT::RException);
   EXPECT_THROW(set.Add("", store), ROOT::RException);
}

TEST(RNTupleOpenZL, CompressorSetFromDirectory)
{
   const auto dir = std::filesystem::temp_directory_path() / "test_ntuple_openzl_compressors";
   std::filesystem::remove_all(dir);
   std::filesystem::create_directories(dir);
   std::ofstream(dir / "store.zlc", std::ios::binary) << SerializedCompressor(ZL_GRAPH_STORE);
   {
      std::ofstream index(dir / ROOT::Experimental::ROpenZLCompressorSet::kIndexFileName);
      index << "# key file\n\nenergy store.zlc\ntype:Index64\tstore.zlc\n";
   }
   auto set = ROOT::Experimental::ROpenZLCompressorSet::FromDirectory(dir.string());
   EXPECT_EQ((std::vector<std::string>{"energy", "type:Index64"}), set.GetKeys());
   // Keys that name the same file share one compressor
   EXPECT_EQ(set.Find("energy", 0, ROOT::ENTupleColumnType::kReal32),
             set.Find("x", 0, ROOT::ENTupleColumnType::kIndex64));
   EXPECT_EQ(*set.GetSerialized("energy"), *set.GetSerialized("type:Index64"));

   std::ofstream(dir / ROOT::Experimental::ROpenZLCompressorSet::kIndexFileName) << "energy missing.zlc\n";
   EXPECT_THROW(ROOT::Experimental::ROpenZLCompressorSet::FromDirectory(dir.string()), ROOT::RException);
   std::ofstream(dir / ROOT::Experimental::ROpenZLCompressorSet::kIndexFileName) << "lonelykey\n";
   EXPECT_THROW(ROOT::Experimental::ROpenZLCompressorSet::FromDirectory(dir.string()), ROOT::RException);
   std::filesystem::remove_all(dir);
   EXPECT_THROW(ROOT::Experimental::ROpenZLCompressorSet::FromDirectory(dir.string()), ROOT::RException);
}

class RNTupleOpenZLSet : public ::testing::TestWithParam<bool> {};

TEST_P(RNTupleOpenZLSet, Write)
{
   FileRaii builtinGuard("test_ntuple_openzl_set_builtin.root");
   FileRaii setGuard("test_ntuple_openzl_set.root");
   auto options = RNTupleWriteOptions();
   options.SetCompression(ROOT::RCompressionSetting::EAlgorithm::kOpenZL, 5);
   options.SetUseBufferedWrite(GetParam());
   WriteSample(builtinGuard.GetPath(), options);

   // RNTuple never stores a page larger than its input, so the compressor is recognised by its size instead:
   // plain zstd compresses the floats differently from OpenZL's built-in numeric graph.
   auto set = std::make_shared<ROOT::Experimental::ROpenZLCompressorSet>();
   set->Add("energy", SerializedCompressor(ZL_GRAPH_ZSTD));
   options.SetOpenZLCompressors(set);
   WriteSample(setGuard.GetPath(), options);

   const auto energyBuiltin = ColumnBytes(builtinGuard.GetPath(), "energy");
   const auto energySet = ColumnBytes(setGuard.GetPath(), "energy");
   EXPECT_EQ(energyBuiltin.second, energySet.second);
   EXPECT_LT(energySet.first, energySet.second);
   EXPECT_NE(energyBuiltin.first, energySet.first);
   EXPECT_EQ(ColumnBytes(builtinGuard.GetPath(), "adc"), ColumnBytes(setGuard.GetPath(), "adc"));
   CheckSample(setGuard.GetPath());

   // The set does nothing with another algorithm
   options.SetCompression(ROOT::RCompressionSetting::EAlgorithm::kZSTD, 5);
   WriteSample(setGuard.GetPath(), options);
   options.SetOpenZLCompressors(nullptr);
   WriteSample(builtinGuard.GetPath(), options);
   EXPECT_EQ(ColumnBytes(builtinGuard.GetPath(), "energy"), ColumnBytes(setGuard.GetPath(), "energy"));
}

INSTANTIATE_TEST_SUITE_P(Buffered, RNTupleOpenZLSet, ::testing::Values(true, false));

TEST(RNTupleOpenZL, MergeWithCompressorSet)
{
   FileRaii inGuard("test_ntuple_openzl_merge_in.root");
   FileRaii outGuard("test_ntuple_openzl_merge_out.root");
   auto options = RNTupleWriteOptions();
   options.SetCompression(ROOT::RCompressionSetting::EAlgorithm::kOpenZL, 5);
   WriteSample(inGuard.GetPath(), options);
   {
      const auto [stored, raw] = ColumnBytes(inGuard.GetPath(), "energy");
      EXPECT_LT(stored, raw);
   }

   // Same compression settings: only the columns with a compressor are recompressed.
   auto set = std::make_shared<ROOT::Experimental::ROpenZLCompressorSet>();
   set->Add("energy", SerializedCompressor(ZL_GRAPH_ZSTD));
   options.SetOpenZLCompressors(set);
   {
      auto source = RPageSource::Create("ntpl", inGuard.GetPath());
      std::vector<RPageSource *> sources{source.get()};
      auto destination = std::make_unique<RPageSinkFile>("ntpl", outGuard.GetPath(), options);
      RNTupleMerger merger{std::move(destination)};
      auto res = merger.Merge(sources);
      ASSERT_TRUE(bool(res)) << res.GetError()->GetReport();
   }
   EXPECT_NE(ColumnBytes(inGuard.GetPath(), "energy").first, ColumnBytes(outGuard.GetPath(), "energy").first);
   EXPECT_EQ(ColumnBytes(inGuard.GetPath(), "adc"), ColumnBytes(outGuard.GetPath(), "adc"));
   CheckSample(outGuard.GetPath());
}
