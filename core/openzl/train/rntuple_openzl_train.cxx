// rntuple-openzl-train: chooses and learns OpenZL compressors for the columns of an RNTuple (experimental OpenZL
// prototype).
//
// Reads the pages of one or more RNTuple files exactly as RNTuple hands them to OpenZL when it writes with OpenZL
// compression: plain columns of 1, 2, 4 or 8 byte little-endian values as numbers, other columns (bit-packed
// booleans) as bytes. Then:
//
// 1. Training: learns an OpenZL compressor with OpenZL's Automated Compressor Explorer (ACE) for every column
//    holding at least --min-bytes of pages, and with --types one per column type on the pages of all its columns.
// 2. Selection: for every column, compresses its pages with each candidate (its own trained compressor, the trained
//    compressor of its type, and the standard graphs zstd and field-LZ) and keeps the smallest, if it is at least
//    --min-gain percent smaller than OpenZL's built-in graph (which ROOT uses for the other columns).
//
// Writes a compressor directory that ROOT reads with ROOT::Experimental::ROpenZLCompressorSet::FromDirectory():
//
//   OUTDIR/compressors.txt   one line "<field>#<column index> <file>" per selected column
//   OUTDIR/*.zlc             the serialized compressors (several columns may share one)
//   OUTDIR/trainings.tsv     per training: pages, bytes, built-in and trained size of its pages, seconds
//   OUTDIR/columns.tsv       per column: type, bytes, built-in size, chosen candidate and its size
//
// The training data must have plain columns: write it uncompressed or with OpenZL (settings 0 or 6xx), with the
// page sizes of the files to compress. Sizes are measured at --level, which should be the level ROOT writes with.
//
// With --dump DIR, writes the pages of the columns that would be trained instead (DIR/<key>/pNNNNN.bin, one file
// per page, and DIR/keys.tsv), for training with OpenZL's command line tool (zli train). Note that zli's numeric
// profiles make compressors that take bytes: ROOT hands them the page as bytes once numbers fail.
//
// Training needs an OpenZL library built with introspection (OPENZL_ALLOW_INTROSPECTION=ON, the default) and its
// training tools; see CMakeLists.txt next to this file.

#include <ROOT/RColumnElementBase.hxx>
#include <ROOT/RNTupleDescriptor.hxx>
#include <ROOT/RNTupleOpenZL.hxx>
#include <ROOT/RNTupleZip.hxx>
#include <ROOT/RPageStorage.hxx>

#include "openzl/codecs/zl_ace.h"
#include "openzl/codecs/zl_field_lz.h"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/openzl.h"
#include "tools/logger/Logger.h"
#include "tools/training/train.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

/// The OpenZL wire format version ROOT writes (core/openzl/src/ZipOpenZL.cxx).
constexpr int kFormatVersion = 27;

struct Options {
   std::string fNTupleName = "Events";
   std::string fOutDir;
   std::vector<std::string> fFiles;
   int fLevel = 5;
   int fMaxTimeSecs = 60;
   int fJobs = 0;    ///< parallel trainings; 0: hardware threads / fThreads
   int fThreads = 4; ///< threads per training
   std::uint64_t fMinBytes = 64 * 1024;
   std::uint64_t fMaxSampleBytes = 64ull << 20;
   double fMinGain = 1.0; ///< percent
   bool fTypes = false;
   bool fStandard = true;
   std::string fDumpDir;
   std::vector<std::string> fOnlyKeys;
};

/// One page, as RNTuple hands it to OpenZL: numbers of fWidth bytes, or bytes if fWidth is 0.
struct Page {
   std::string fBytes;
   int fWidth = 0;
};

struct ColumnData {
   ROOT::ENTupleColumnType fType = ROOT::ENTupleColumnType::kUnknown;
   int fWidth = 0;
   std::vector<Page> fPages;
   std::uint64_t fBytes = 0;
};

struct Job {
   std::string fKey;
   int fWidth = 0;
   std::vector<const Page *> fPages;
   std::uint64_t fBytes = 0;
};

struct TrainResult {
   std::size_t fNPages = 0;
   std::uint64_t fBytes = 0;
   std::uint64_t fBuiltin = 0;
   std::uint64_t fTrained = 0;
   double fSeconds = 0;
   std::string fSerialized;
   std::string fError;
};

/// A compressor that selection may give to a column.
struct Candidate {
   std::string fName; ///< "<column key>", "type:<type>" or "std:<graph>"
   std::string fSerialized;
   std::unique_ptr<openzl::Compressor> fCompressor;
   bool fForNumbers = true; ///< for numeric columns (width > 0), else for byte columns
};

[[noreturn]] void Usage(const char *argv0)
{
   std::fprintf(stderr,
                "usage: %s [options] OUTDIR FILE [FILE...]\n"
                "  -n NAME            RNTuple name (default Events)\n"
                "  --level L          OpenZL level ROOT will write with, for training and measuring (default 5)\n"
                "  --max-time S       training time per compressor in seconds (default 60)\n"
                "  --jobs J           trainings at once (default: hardware threads / --threads)\n"
                "  --threads T        threads per training (default 4)\n"
                "  --min-bytes B      train a column on its own from B bytes of pages on (default 65536)\n"
                "  --max-sample-bytes B   training pages per compressor, at most (default 64 MiB)\n"
                "  --types            also train one compressor per column type\n"
                "  --no-standard      do not offer the standard graphs (zstd, field-LZ) to the columns\n"
                "  --min-gain P       give a column a compressor only if it saves P percent (default 1)\n"
                "  --key KEY          train only this column or type key (repeatable)\n"
                "  --dump DIR         write the pages of the columns to train to DIR instead (OUTDIR unused)\n",
                argv0);
   std::exit(1);
}

Options ParseArgs(int argc, char **argv)
{
   Options o;
   std::vector<std::string> positional;
   for (int i = 1; i < argc; ++i) {
      const std::string a = argv[i];
      auto next = [&]() -> std::string {
         if (i + 1 >= argc)
            Usage(argv[0]);
         return argv[++i];
      };
      if (a == "-n")
         o.fNTupleName = next();
      else if (a == "--level")
         o.fLevel = std::stoi(next());
      else if (a == "--max-time")
         o.fMaxTimeSecs = std::stoi(next());
      else if (a == "--jobs")
         o.fJobs = std::stoi(next());
      else if (a == "--threads")
         o.fThreads = std::stoi(next());
      else if (a == "--min-bytes")
         o.fMinBytes = std::stoull(next());
      else if (a == "--max-sample-bytes")
         o.fMaxSampleBytes = std::stoull(next());
      else if (a == "--min-gain")
         o.fMinGain = std::stod(next());
      else if (a == "--types")
         o.fTypes = true;
      else if (a == "--no-standard")
         o.fStandard = false;
      else if (a == "--key")
         o.fOnlyKeys.push_back(next());
      else if (a == "--dump")
         o.fDumpDir = next();
      else if (!a.empty() && a[0] == '-')
         Usage(argv[0]);
      else
         positional.push_back(a);
   }
   if (positional.size() < 2)
      Usage(argv[0]);
   o.fOutDir = positional[0];
   o.fFiles.assign(positional.begin() + 1, positional.end());
   if (o.fJobs <= 0)
      o.fJobs = std::max(1u, std::thread::hardware_concurrency() / std::max(1, o.fThreads));
   return o;
}

/// Reads the pages of all columns, by column key "<field>#<index>".
std::map<std::string, ColumnData> ReadColumns(const Options &o)
{
   using namespace ROOT::Internal;
   std::map<std::string, ColumnData> columns;
   for (const auto &path : o.fFiles) {
      auto source = RPageSource::Create(o.fNTupleName, path);
      source->Attach();
      source->LoadAllPageLists();
      const auto desc = source->GetSharedDescriptorGuard()->Clone();
      RSealedPage sealed;
      std::vector<unsigned char> sealedBuf;
      for (const auto &column : desc.GetColumnIterable()) {
         if (column.IsAliasColumn())
            continue;
         const auto element = RColumnElementBase::Generate(column);
         const int width = GetCompressionElementWidth(*element);
         const auto key = desc.GetQualifiedFieldName(column.GetFieldId()) + "#" + std::to_string(column.GetIndex());
         auto &data = columns[key];
         data.fType = column.GetType();
         data.fWidth = width;
         const auto id = column.GetPhysicalId();
         for (const auto &cluster : desc.GetClusterIterable()) {
            if (!cluster.ContainsColumn(id) || cluster.GetColumnRange(id).IsSuppressed())
               continue;
            ROOT::NTupleSize_t idx = 0;
            for (const auto &pageInfo : cluster.GetPageRange(id).GetPageInfos()) {
               const ROOT::RNTupleLocalIndex where(cluster.GetId(), idx);
               idx += pageInfo.GetNElements();
               sealed = RSealedPage();
               source->LoadSealedPage(id, where, sealed);
               sealedBuf.resize(sealed.GetBufferSize());
               sealed.SetBuffer(sealedBuf.data());
               source->LoadSealedPage(id, where, sealed);
               Page page;
               page.fWidth = width;
               page.fBytes.resize(element->GetPackedSize(sealed.GetNElements()));
               if (page.fBytes.empty())
                  continue;
               RNTupleDecompressor::Unzip(sealed.GetBuffer(), sealed.GetDataSize(), page.fBytes.size(),
                                          page.fBytes.data());
               data.fBytes += page.fBytes.size();
               data.fPages.push_back(std::move(page));
            }
         }
      }
   }
   std::size_t nBytes = 0;
   for (const auto &[key, data] : columns)
      nBytes += (data.fWidth == 0);
   std::fprintf(stderr, "read %zu columns from %zu file(s), %zu of them compressed as bytes\n", columns.size(),
                o.fFiles.size(), nBytes);
   return columns;
}

/// Pages for a compressor: all of them, or a random choice of them up to the byte cap.
Job MakeJob(const std::string &key, int width, std::vector<const Page *> pages, std::uint64_t maxBytes)
{
   Job job;
   job.fKey = key;
   job.fWidth = width;
   std::mt19937 gen(12345);
   std::shuffle(pages.begin(), pages.end(), gen);
   for (const auto *p : pages) {
      if (job.fBytes > 0 && job.fBytes + p->fBytes.size() > maxBytes)
         continue;
      job.fPages.push_back(p);
      job.fBytes += p->fBytes.size();
   }
   return job;
}

std::string TypeKey(ROOT::ENTupleColumnType type)
{
   return std::string("type:") + ROOT::Internal::RColumnElementBase::GetColumnTypeName(type);
}

std::vector<Job> MakeJobs(const Options &o, const std::map<std::string, ColumnData> &columns)
{
   std::vector<Job> jobs;
   std::map<ROOT::ENTupleColumnType, std::vector<const Page *>> byType;
   std::map<ROOT::ENTupleColumnType, int> widthOfType;
   for (const auto &[key, data] : columns) {
      for (const auto &p : data.fPages)
         byType[data.fType].push_back(&p);
      widthOfType[data.fType] = data.fWidth;
      if (data.fBytes >= o.fMinBytes) {
         std::vector<const Page *> pages;
         for (const auto &p : data.fPages)
            pages.push_back(&p);
         jobs.push_back(MakeJob(key, data.fWidth, std::move(pages), o.fMaxSampleBytes));
      }
   }
   if (o.fTypes) {
      for (auto &[type, pages] : byType)
         jobs.push_back(MakeJob(TypeKey(type), widthOfType[type], std::move(pages), o.fMaxSampleBytes));
   }
   if (!o.fOnlyKeys.empty()) {
      jobs.erase(std::remove_if(jobs.begin(), jobs.end(),
                                [&](const Job &j) {
                                   return std::find(o.fOnlyKeys.begin(), o.fOnlyKeys.end(), j.fKey) ==
                                          o.fOnlyKeys.end();
                                }),
                 jobs.end());
   }
   // Largest first, so that the long trainings start early
   std::sort(jobs.begin(), jobs.end(), [](const Job &a, const Job &b) { return a.fBytes > b.fBytes; });
   return jobs;
}

/// Compressed size of the pages with a compressor, as ROOT compresses them: same format version and level, numbers
/// (then bytes, if the graph declares bytes) or bytes, the built-in graph if the compressor fails, and the page
/// stored as is if it does not shrink. ROOT's 9-byte block header is left out.
std::uint64_t CompressedSize(const ZL_Compressor *compressor, const std::vector<const Page *> &pages, int level)
{
   ZL_CCtx *cctx = ZL_CCtx_create();
   std::uint64_t total = 0;
   std::vector<char> dst;
   auto compress = [&](const ZL_Compressor *c, const Page &p, bool asNumbers) -> std::size_t {
      const auto n = p.fBytes.size();
      ZL_TypedRef *input = asNumbers ? ZL_TypedRef_createNumeric(p.fBytes.data(), p.fWidth, n / p.fWidth)
                                     : ZL_TypedRef_createSerial(p.fBytes.data(), n);
      ZL_Report r = ZL_CCtx_refCompressor(cctx, c);
      if (!ZL_isError(r))
         r = ZL_CCtx_setParameter(cctx, ZL_CParam_formatVersion, kFormatVersion);
      if (!ZL_isError(r))
         r = ZL_CCtx_setParameter(cctx, ZL_CParam_compressionLevel, level);
      if (!ZL_isError(r))
         r = ZL_CCtx_compressTypedRef(cctx, dst.data(), dst.size(), input);
      ZL_TypedRef_free(input);
      return (ZL_isError(r) || ZL_validResult(r) >= n) ? 0 : ZL_validResult(r);
   };
   static const auto builtinNumeric = [] {
      ZL_Compressor *c = ZL_Compressor_create();
      ZL_Compressor_selectStartingGraphID(c, ZL_GRAPH_TRANSFORMER_NUMERIC);
      return c;
   }();
   static const auto builtinSerial = [] {
      ZL_Compressor *c = ZL_Compressor_create();
      ZL_Compressor_selectStartingGraphID(c, ZL_GRAPH_COMPRESS_GENERIC);
      return c;
   }();
   bool takesSerial = true;
   if (compressor) {
      ZL_GraphID start;
      ZL_Compressor_getStartingGraphID(compressor, &start);
      takesSerial = ZL_Compressor_Graph_getInput0Mask(compressor, start) & ZL_Type_serial;
   }
   for (const auto *p : pages) {
      const bool numbers = p->fWidth > 0;
      dst.resize(ZL_compressBound(p->fBytes.size()) + 1024);
      std::size_t size = 0;
      if (compressor) {
         if (numbers)
            size = compress(compressor, *p, true);
         if (size == 0 && (takesSerial || !numbers))
            size = compress(compressor, *p, false);
      }
      if (size == 0)
         size = compress(numbers ? builtinNumeric : builtinSerial, *p, numbers);
      total += size == 0 ? p->fBytes.size() : size;
   }
   ZL_CCtx_free(cctx);
   return total;
}

std::uint64_t PagesBuiltinSize(const std::vector<const Page *> &pages, int level)
{
   return CompressedSize(nullptr, pages, level);
}

TrainResult Train(const Options &o, const Job &job)
{
   TrainResult res;
   res.fNPages = job.fPages.size();
   res.fBytes = job.fBytes;
   const auto t0 = std::chrono::steady_clock::now();
   try {
      res.fBuiltin = PagesBuiltinSize(job.fPages, o.fLevel);

      openzl::Compressor compressor;
      compressor.setParameter(openzl::CParam::FormatVersion, kFormatVersion);
      compressor.setParameter(openzl::CParam::CompressionLevel, o.fLevel);
      compressor.selectStartingGraph(ZL_Compressor_buildACEGraphWithDefault(
         compressor.get(), job.fWidth > 0 ? ZL_GRAPH_NUMERIC : ZL_GRAPH_COMPRESS_GENERIC));

      std::vector<openzl::training::MultiInput> inputs;
      for (const auto *p : job.fPages) {
         openzl::training::MultiInput mi;
         if (p->fWidth > 0)
            mi.add(openzl::Input::refNumeric(p->fBytes.data(), p->fWidth, p->fBytes.size() / p->fWidth));
         else
            mi.add(openzl::Input::refSerial(p->fBytes.data(), p->fBytes.size()));
         inputs.push_back(std::move(mi));
      }
      openzl::training::TrainParams params;
      params.compressorGenFunc = [](openzl::poly::string_view serialized, openzl::poly::string_view) {
         auto c = std::make_unique<openzl::Compressor>();
         c->deserialize(serialized);
         return c;
      };
      params.threads = o.fThreads;
      params.maxTimeSecs = o.fMaxTimeSecs;
      params.noClustering = true;
      params.maxTotalSizeMb = (o.fMaxSampleBytes >> 20) + 1;
      auto candidates = openzl::training::train(inputs, compressor, params);
      if (candidates.empty())
         throw std::runtime_error("training gave no compressor");
      res.fSerialized = candidates.front().serializedCompressor;

      openzl::Compressor trained;
      trained.deserialize(res.fSerialized);
      res.fTrained = CompressedSize(trained.get(), job.fPages, o.fLevel);
   } catch (const std::exception &e) {
      res.fError = e.what();
   }
   res.fSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   return res;
}

/// Runs work(i) for i in [0, n) on nThreads threads.
void Parallel(std::size_t n, int nThreads, const std::function<void(std::size_t)> &work)
{
   std::atomic<std::size_t> next{0};
   std::vector<std::thread> threads;
   for (int t = 0; t < std::min<int>(nThreads, n); ++t) {
      threads.emplace_back([&] {
         for (std::size_t i; (i = next++) < n;)
            work(i);
      });
   }
   for (auto &t : threads)
      t.join();
}

std::string SafeName(const std::string &key)
{
   std::string s;
   for (char c : key)
      s += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-') ? c : '_';
   return s;
}

int Dump(const Options &o, const std::vector<Job> &jobs)
{
   namespace fs = std::filesystem;
   fs::create_directories(o.fDumpDir);
   std::ofstream keys(fs::path(o.fDumpDir) / "keys.tsv");
   keys << "key\tdir\twidth\tpages\tbytes\n";
   for (const auto &job : jobs) {
      const auto dir = fs::path(o.fDumpDir) / SafeName(job.fKey);
      fs::create_directories(dir);
      int i = 0;
      for (const auto *p : job.fPages) {
         char name[32];
         std::snprintf(name, sizeof(name), "p%05d.bin", i++);
         std::ofstream(dir / name, std::ios::binary).write(p->fBytes.data(), p->fBytes.size());
      }
      keys << job.fKey << "\t" << dir.filename().string() << "\t" << job.fWidth << "\t" << job.fPages.size() << "\t"
           << job.fBytes << "\n";
   }
   std::fprintf(stderr, "wrote the pages of %zu keys to %s\n", jobs.size(), o.fDumpDir.c_str());
   return 0;
}

std::string StandardCompressor(ZL_GraphID graph)
{
   openzl::Compressor c;
   c.setParameter(openzl::CParam::FormatVersion, kFormatVersion);
   c.selectStartingGraph(graph);
   return c.serialize();
}

} // anonymous namespace

int main(int argc, char **argv)
{
   namespace fs = std::filesystem;
   const auto o = ParseArgs(argc, argv);
   openzl::tools::logger::Logger::instance().setGlobalLoggerVerbosity(openzl::tools::logger::ERRORS);

   const auto columns = ReadColumns(o);
   const auto jobs = MakeJobs(o, columns);
   std::uint64_t totalBytes = 0, jobBytes = 0;
   for (const auto &[key, data] : columns)
      totalBytes += data.fBytes;
   for (const auto &job : jobs)
      if (job.fKey.rfind("type:", 0) != 0)
         jobBytes += job.fBytes;
   std::fprintf(stderr, "%zu compressors to train; the columns trained on their own hold %.1f %% of %.2f MB\n",
                jobs.size(), 100. * jobBytes / std::max<std::uint64_t>(totalBytes, 1), totalBytes / 1e6);
   if (!o.fDumpDir.empty())
      return Dump(o, jobs);
   fs::create_directories(o.fOutDir);

   // 1. Training
   std::vector<TrainResult> trained(jobs.size());
   std::mutex printLock;
   std::size_t nDone = 0;
   Parallel(jobs.size(), o.fJobs, [&](std::size_t i) {
      trained[i] = Train(o, jobs[i]);
      const auto &r = trained[i];
      std::lock_guard<std::mutex> lock(printLock);
      std::fprintf(stderr, "[%zu/%zu] %-50s %9.3f MB  built-in %8.3f  trained %8.3f  (%.0f s)%s%s\n", ++nDone,
                   jobs.size(), jobs[i].fKey.c_str(), r.fBytes / 1e6, r.fBuiltin / 1e6, r.fTrained / 1e6, r.fSeconds,
                   r.fError.empty() ? "" : "  ERROR: ", r.fError.c_str());
   });
   {
      std::ofstream tsv(fs::path(o.fOutDir) / "trainings.tsv");
      tsv << "key\twidth\tpages\tbytes\tbuiltin\ttrained\tseconds\terror\n";
      for (std::size_t i = 0; i < jobs.size(); ++i) {
         const auto &r = trained[i];
         tsv << jobs[i].fKey << "\t" << jobs[i].fWidth << "\t" << r.fNPages << "\t" << r.fBytes << "\t" << r.fBuiltin
             << "\t" << r.fTrained << "\t" << r.fSeconds << "\t" << r.fError << "\n";
      }
   }

   // 2. Candidates
   std::map<std::string, Candidate> candidates;
   auto addCandidate = [&](const std::string &name, std::string serialized, bool forNumbers) {
      Candidate c;
      c.fName = name;
      c.fSerialized = std::move(serialized);
      c.fCompressor = std::make_unique<openzl::Compressor>();
      c.fCompressor->deserialize(c.fSerialized);
      c.fForNumbers = forNumbers;
      candidates[name] = std::move(c);
   };
   for (std::size_t i = 0; i < jobs.size(); ++i) {
      if (trained[i].fError.empty() && trained[i].fTrained < trained[i].fBuiltin)
         addCandidate(jobs[i].fKey, trained[i].fSerialized, jobs[i].fWidth > 0);
   }
   if (o.fStandard) {
      addCandidate("std:zstd", StandardCompressor(ZL_GRAPH_ZSTD), true);
      addCandidate("std:field_lz", StandardCompressor(ZL_GRAPH_FIELD_LZ), true);
      addCandidate("std:zstd-bytes", StandardCompressor(ZL_GRAPH_ZSTD), false);
   }

   // 3. Selection, column by column
   struct Choice {
      std::string fKey;
      const ColumnData *fData = nullptr;
      std::uint64_t fBuiltin = 0;
      std::string fBest; ///< candidate name, empty: built-in
      std::uint64_t fBestSize = 0;
   };
   std::vector<Choice> choices;
   for (const auto &[key, data] : columns)
      choices.push_back({key, &data, 0, "", 0});
   Parallel(choices.size(), std::thread::hardware_concurrency(), [&](std::size_t i) {
      auto &ch = choices[i];
      std::vector<const Page *> pages;
      for (const auto &p : ch.fData->fPages)
         pages.push_back(&p);
      ch.fBuiltin = PagesBuiltinSize(pages, o.fLevel);
      ch.fBestSize = ch.fBuiltin;
      const bool numbers = ch.fData->fWidth > 0;
      for (const auto &[name, c] : candidates) {
         const bool applies = (name == ch.fKey) || (name == TypeKey(ch.fData->fType)) ||
                              (name.rfind("std:", 0) == 0 && c.fForNumbers == numbers);
         if (!applies)
            continue;
         const auto size = CompressedSize(c.fCompressor->get(), pages, o.fLevel);
         if (size < ch.fBestSize) {
            ch.fBestSize = size;
            ch.fBest = name;
         }
      }
      // Keep only clear gains: a small one on the training pages may be a loss on other data.
      if (!ch.fBest.empty() && (ch.fBuiltin - ch.fBestSize) < o.fMinGain / 100. * ch.fBuiltin) {
         ch.fBest.clear();
         ch.fBestSize = ch.fBuiltin;
      }
   });

   // 4. Output
   std::map<std::string, std::string> fileOf; // candidate name -> file
   std::ofstream index(fs::path(o.fOutDir) / ROOT::Experimental::ROpenZLCompressorSet::kIndexFileName);
   std::ofstream tsv(fs::path(o.fOutDir) / "columns.tsv");
   index << "# written by rntuple-openzl-train: level " << o.fLevel << ", " << o.fMaxTimeSecs
         << " s per training, min gain " << o.fMinGain << " %\n";
   tsv << "key\ttype\tbytes\tbuiltin\tchosen\tsize\n";
   std::uint64_t sumBuiltin = 0, sumChosen = 0;
   std::map<std::string, int> nChosen;
   for (const auto &ch : choices) {
      sumBuiltin += ch.fBuiltin;
      sumChosen += ch.fBestSize;
      tsv << ch.fKey << "\t" << ROOT::Internal::RColumnElementBase::GetColumnTypeName(ch.fData->fType) << "\t"
          << ch.fData->fBytes << "\t" << ch.fBuiltin << "\t" << (ch.fBest.empty() ? "builtin" : ch.fBest) << "\t"
          << ch.fBestSize << "\n";
      if (ch.fBest.empty())
         continue;
      auto &file = fileOf[ch.fBest];
      if (file.empty()) {
         char name[32];
         std::snprintf(name, sizeof(name), "c%04zu.zlc", fileOf.size() - 1);
         file = name;
         const auto &bytes = candidates.at(ch.fBest).fSerialized;
         std::ofstream(fs::path(o.fOutDir) / file, std::ios::binary).write(bytes.data(), bytes.size());
      }
      index << ch.fKey << " " << file << "\n";
      const auto kind = ch.fBest.rfind("std:", 0) == 0 || ch.fBest.rfind("type:", 0) == 0 ? ch.fBest : "own";
      ++nChosen[kind];
   }
   std::fprintf(stderr, "on the training pages: built-in %.3f MB, chosen %.3f MB (%+.2f %%)\n", sumBuiltin / 1e6,
                sumChosen / 1e6, 100. * (double(sumChosen) / std::max<std::uint64_t>(sumBuiltin, 1) - 1));
   for (const auto &[kind, n] : nChosen)
      std::fprintf(stderr, "  %4d columns: %s\n", n, kind.c_str());
   std::fprintf(stderr, "%zu compressor files in %s\n", fileOf.size(), o.fOutDir.c_str());
   return 0;
}
