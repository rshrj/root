#include "ntuple_test.hxx"

#include <random>

namespace {

ROOT::ENTupleColumnType ColumnType(const ROOT::RNTupleDescriptor &desc, std::string_view fieldName)
{
   const auto &ids = desc.GetFieldDescriptor(desc.FindFieldId(fieldName)).GetLogicalColumnIds();
   return desc.GetColumnDescriptor(ids.at(0)).GetType();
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
