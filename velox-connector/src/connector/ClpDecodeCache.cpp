/*
 * Copyright (c) Facebook, Inc. and its affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "connector/ClpDecodeCache.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#include <folly/File.h>
#include <folly/FileUtil.h>
#include <folly/ScopeGuard.h>
#include <folly/String.h>
#include <folly/hash/Checksum.h>
#include <folly/hash/FnvHash.h>

#include "velox/serializers/PrestoSerializer.h"

namespace facebook::velox::connector::clp {

namespace {

constexpr std::string_view kEntryMagic = "CLPDCACH";
// V2 payload: consecutive native Presto pages with LZ4 and lossless timestamps.
constexpr uint32_t kEntryVersion = 2;
const serializer::presto::PrestoVectorSerde::PrestoOptions kPageOptions{
    true,
    common::CompressionKind_LZ4};
constexpr std::string_view kEntryPrefix = "clpcache_";
constexpr std::string_view kEntrySuffix = ".bin";

std::string defaultDirectory() {
  const char* temporary = std::getenv("TMPDIR");
  const std::string base =
      (nullptr != temporary && '\0' != *temporary) ? temporary : "/tmp";
  return base + "/clp_decode_cache";
}

// A fresh descriptor per operation makes flock serialize both threads and
// processes.
folly::File lockDirectory(const std::string& directory) {
  folly::File lock(
      directory + "/.lock", O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
  lock.lock();
  return lock;
}

bool writeAtomically(const std::string& path, const std::string& data) {
  return folly::writeFileAtomicNoThrow(
             path,
             data,
             folly::WriteFileAtomicOptions().setPermissions(0600)) == 0;
}

void createPrivateDirectory(const std::string& directory) {
  if (::mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) {
    throw std::system_error(errno, std::generic_category(), directory);
  }
  struct stat st;
  if (::lstat(directory.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      st.st_uid != ::geteuid() || (st.st_mode & 0077) != 0) {
    throw std::system_error(
        std::make_error_code(std::errc::permission_denied), directory);
  }
}

// The lock file also holds the aggregate size and count of published entries.
// Invalidate before modifying the directory. A writer interrupted before saving
// the new totals leaves an empty or short record and the next writer rescans.
struct Usage {
  uint64_t bytes{0};
  uint64_t entries{0};
};

void invalidateUsage(int fd) {
  if (::ftruncate(fd, 0) != 0) {
    throw std::system_error(
        errno, std::generic_category(), "Invalidating cache usage");
  }
}

std::optional<Usage> readUsage(int fd) {
  Usage usage;
  if (folly::preadFull(fd, &usage, sizeof(usage), 0) != sizeof(usage)) {
    return std::nullopt;
  }
  return usage;
}

void saveUsage(int fd, const Usage& usage) {
  // A partial write leaves the record short. The entries themselves are valid.
  folly::pwriteFull(fd, &usage, sizeof(usage), 0);
}

struct Entry {
  std::filesystem::path path;
  uint64_t bytes;
  std::filesystem::file_time_type modified;
};

bool isTemporarySibling(std::string_view name) {
  constexpr size_t kTempSuffixSize = 7; // folly appends ".XXXXXX"
  constexpr std::string_view kCapacity = ".capacity";
  auto hasTempSuffix = [&](size_t baseSize) {
    return name.size() == baseSize + kTempSuffixSize && name[baseSize] == '.';
  };
  if (name.starts_with(kCapacity) && hasTempSuffix(kCapacity.size())) {
    return true;
  }
  const size_t entryNameSize = kEntryPrefix.size() + 16 + kEntrySuffix.size();
  if (!name.starts_with(kEntryPrefix) || !hasTempSuffix(entryNameSize)) {
    return false;
  }
  if (name.substr(kEntryPrefix.size() + 16, kEntrySuffix.size()) !=
      kEntrySuffix) {
    return false;
  }
  const auto hex = name.substr(kEntryPrefix.size(), 16);
  return std::all_of(hex.begin(), hex.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

struct DirectoryScan {
  Usage usage;
  std::vector<Entry> entries;

  explicit DirectoryScan(
      const std::string& directory,
      const std::string& replacing = {}) {
    for (const auto& file : std::filesystem::directory_iterator(directory)) {
      const auto name = file.path().filename().string();
      if (isTemporarySibling(name)) {
        if (file.is_regular_file()) {
          std::error_code error;
          if (std::filesystem::remove(file.path(), error)) {
            continue;
          }
          // Account for debris that could not be removed so eviction can
          // retry and it still counts against the cache budget.
          entries.push_back(
              {file.path(), file.file_size(), file.last_write_time()});
          usage.bytes += entries.back().bytes;
          ++usage.entries;
        }
        continue;
      }
      if (!name.starts_with(kEntryPrefix) || !name.ends_with(kEntrySuffix) ||
          file.path() == replacing || !file.is_regular_file()) {
        continue;
      }
      entries.push_back(
          {file.path(), file.file_size(), file.last_write_time()});
      usage.bytes += entries.back().bytes;
      ++usage.entries;
    }
  }

  // Evict in batches so a full cache can admit subsequent writes without
  // walking and sorting the directory for every new split.
  uint64_t evict(
      uint64_t availableBytes,
      uint64_t availableEntries,
      bool reserveHeadroom) {
    if (usage.bytes <= availableBytes && usage.entries <= availableEntries) {
      return 0;
    }
    if (reserveHeadroom) {
      if (usage.bytes > availableBytes) {
        availableBytes -= availableBytes / 10;
      }
      if (usage.entries > availableEntries) {
        availableEntries -= availableEntries / 10;
      }
    }
    if (availableEntries > 0) {
      std::sort(
          entries.begin(), entries.end(), [](const auto& a, const auto& b) {
            return a.modified < b.modified;
          });
    }
    uint64_t removed = 0;
    for (const auto& entry : entries) {
      if (usage.bytes <= availableBytes && usage.entries <= availableEntries) {
        break;
      }
      std::filesystem::remove(entry.path);
      usage.bytes -= entry.bytes;
      --usage.entries;
      ++removed;
    }
    return removed;
  }
};

uint32_t entryChecksum(std::string_view bytes) {
  return folly::crc32(
      reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

void writeU32(std::ostream& out, uint32_t value) {
  out.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

// The complete-entry checksum catches a truncated final page, including when
// the file ends exactly on a page boundary. Verify it before returning any
// rows.
std::optional<size_t> pagesOffset(std::string_view data, std::string_view key) {
  const size_t headerSize = kEntryMagic.size() + 2 * sizeof(uint32_t);
  if (data.size() < headerSize + sizeof(uint32_t) ||
      !data.starts_with(kEntryMagic)) {
    return std::nullopt;
  }
  const char* fields = data.data() + kEntryMagic.size();
  const auto version = folly::loadUnaligned<uint32_t>(fields);
  const auto keySize =
      folly::loadUnaligned<uint32_t>(fields + sizeof(uint32_t));
  const size_t checksumOffset = data.size() - sizeof(uint32_t);
  if (version != kEntryVersion || keySize != key.size() ||
      keySize > checksumOffset - headerSize ||
      data.substr(headerSize, keySize) != key ||
      folly::loadUnaligned<uint32_t>(data.data() + checksumOffset) !=
          entryChecksum(data.substr(0, checksumOffset))) {
    return std::nullopt;
  }
  return headerSize + keySize;
}

} // namespace

CachedSplit::CachedSplit(std::string data, size_t pagesOffset)
    : data_(std::move(data)),
      empty_(pagesOffset == data_.size() - sizeof(uint32_t)),
      input_({ByteRange{
          reinterpret_cast<uint8_t*>(data_.data() + pagesOffset),
          static_cast<int64_t>(data_.size() - pagesOffset - sizeof(uint32_t)),
          0}}) {}

RowVectorPtr CachedSplit::next(
    memory::MemoryPool* pool,
    const RowTypePtr& outputType,
    uint64_t maxRows) {
  while (!page_) {
    if (input_.atEnd()) {
      return nullptr;
    }
    getNamedVectorSerde("Presto")->deserialize(
        &input_, pool, readType_ ? readType_ : outputType, &page_, &kPageOptions);
    pageOffset_ = 0;
    // Apply the narrower predicate in the layout the page was stored in,
    // before selecting the requested channels.
    if (filter_) {
      page_ = filter_->apply(std::move(page_));
    }
    if (!page_) {
      continue;
    }
    if (readType_) {
      std::vector<VectorPtr> children;
      children.reserve(channels_.size());
      for (auto channel : channels_) {
        children.push_back(page_->childAt(channel));
      }
      page_ = std::make_shared<RowVector>(
          pool,
          outputType,
          page_->nulls(),
          page_->size(),
          std::move(children));
    }
  }
  const auto count = static_cast<vector_size_t>(std::min<uint64_t>(
      std::max<uint64_t>(1, maxRows), page_->size() - pageOffset_));
  if (count == page_->size()) {
    return std::move(page_);
  }
  auto rows =
      std::static_pointer_cast<RowVector>(page_->slice(pageOffset_, count));
  pageOffset_ += count;
  if (pageOffset_ == page_->size()) {
    page_.reset();
  }
  return rows;
}

CachedSplitBuilder::CachedSplitBuilder(
    ClpDecodeCache& cache,
    std::string key,
    uint64_t byteLimit)
    : cache_(cache), key_(std::move(key)), byteLimit_(byteLimit) {
  if (key_.size() > std::numeric_limits<uint32_t>::max() ||
      kEntryMagic.size() + 3 * sizeof(uint32_t) + key_.size() > byteLimit_) {
    output_.setstate(std::ios::failbit);
    return;
  }
  output_.write(kEntryMagic.data(), kEntryMagic.size());
  writeU32(output_, kEntryVersion);
  writeU32(output_, static_cast<uint32_t>(key_.size()));
  output_.write(key_.data(), key_.size());
}

CachedSplitBuilder::~CachedSplitBuilder() {
  cache_.slots_.release();
  if (!finished_) {
    ++cache_.aborts_;
  }
}

bool CachedSplitBuilder::append(const RowVectorPtr& batch) {
  if (!output_) {
    return false;
  }
  if (batch->size() == 0) {
    return true;
  }
  // Materialize while the cursor still owns this batch. Reader failures must
  // propagate through the scan just as they do on the uncached path.
  batch->loadedVector();
  try {
    if (!serializer_) {
      serializer_ = getNamedVectorSerde("Presto")->createBatchSerializer(
          batch->pool(), &kPageOptions);
    }
    if (!output_) {
      return false;
    }
    const uint64_t used = static_cast<uint64_t>(output_.tellp());
    if (used + sizeof(uint32_t) > byteLimit_) {
      return false;
    }
    const uint64_t remaining = byteLimit_ - used - sizeof(uint32_t);
    OStreamOutputStream stream(&output_);
    const auto flatBytes = batch->estimateFlatSize();
    if (flatBytes <= remaining) {
      serializer_->serialize(batch, &stream);
      return output_.good() &&
          static_cast<uint64_t>(output_.tellp()) + sizeof(uint32_t) <= byteLimit_;
    }

    // A constant or dictionary can have a large flattened size and a small
    // Presto representation. Size the selected rows in their wire encoding.
    // The serde's size counter is signed 32-bit; start with smaller ranges
    // when the whole batch could overflow it.
    const uint64_t pieces =
        1 + (flatBytes - 1) / std::numeric_limits<int32_t>::max();
    IndexRange range{
        0,
        static_cast<vector_size_t>(1 + (batch->size() - 1) / pieces)};
    Scratch scratch;
    const folly::Range<const IndexRange*> selected(&range, 1);
    while (range.begin < batch->size()) {
      if (!output_) {
        return false;
      }
      const uint64_t written = static_cast<uint64_t>(output_.tellp());
      if (written + sizeof(uint32_t) > byteLimit_) {
        return false;
      }
      const uint64_t remainingBytes =
          byteLimit_ - written - sizeof(uint32_t);
      vector_size_t bytes = 0;
      auto* size = &bytes;
      serializer_->estimateSerializedSize(batch, selected, &size, scratch);
      if (bytes < 0 || static_cast<uint64_t>(bytes) > remainingBytes) {
        if (range.size == 1) {
          return false;
        }
        range.size /= 2;
        continue;
      }
      serializer_->serialize(batch, selected, scratch, &stream);
      if (!output_ ||
          static_cast<uint64_t>(output_.tellp()) + sizeof(uint32_t) >
              byteLimit_) {
        return false;
      }
      range.begin += range.size;
      range.size = std::min(range.size, batch->size() - range.begin);
    }
    return true;
  } catch (const VeloxException& error) {
    LOG_FIRST_N(WARNING, 1)
        << "CLP cache page serialization failed: " << error.what();
    return false;
  }
}

bool CachedSplitBuilder::publish() {
  finished_ = true;
  if (!output_) {
    ++cache_.skips_;
    return false;
  }
  auto data = std::move(output_).str();
  const uint32_t checksum = entryChecksum(data);
  data.append(reinterpret_cast<const char*>(&checksum), sizeof(checksum));
  return cache_.insert(key_, data);
}

ClpDecodeCache::ClpDecodeCache(const std::string& catalog, Options options)
    : options_(std::move(options)),
      root_(
          options_.directory.empty() ? defaultDirectory() : options_.directory),
      directory_(root_ + "/catalog-" + folly::hexlify(catalog)),
      slots_(options_.maxConcurrentCaptures) {}

void ClpDecodeCache::ensureDirectory() {
  std::call_once(initialized_, [&] {
    if (options_.directory.empty()) {
      createPrivateDirectory(root_);
    } else {
      std::filesystem::create_directories(root_);
    }
    createPrivateDirectory(directory_);
    auto lock = lockDirectory(directory_);
    invalidateUsage(lock.fd());
    DirectoryScan scan(directory_);
    evictions_ += scan.evict(capacity(), options_.maxEntries, false);
    saveUsage(lock.fd(), scan.usage);
  });
}

uint64_t ClpDecodeCache::capacity() const {
  std::ifstream meta(directory_ + "/.capacity");
  uint64_t bytes;
  if (meta >> bytes && bytes > 0) {
    return std::min(bytes, options_.capacityBytes);
  }
  return options_.capacityBytes;
}

std::string ClpDecodeCache::entryPath(const std::string& key) const {
  // The full key in the entry distinguishes filename hash collisions.
  return fmt::format(
      "{}/{}{:016x}{}",
      directory_,
      kEntryPrefix,
      folly::hash::fnv64_buf_FIXED(key.data(), key.size()),
      kEntrySuffix);
}

std::unique_ptr<CachedSplit> ClpDecodeCache::loadFromDisk(
    const std::string& key) const {
  const int fd = ::open(
      entryPath(key).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    return nullptr;
  }
  folly::File file(fd, true);
  struct stat status;
  if (::fstat(file.fd(), &status) != 0 || !S_ISREG(status.st_mode) ||
      status.st_size <= 0 ||
      static_cast<uint64_t>(status.st_size) > options_.entryBytes) {
    return nullptr;
  }
  std::string data(static_cast<size_t>(status.st_size), '\0');
  if (folly::preadFull(file.fd(), data.data(), data.size(), 0) !=
      status.st_size) {
    return nullptr;
  }
  const auto offset = pagesOffset(data, key);
  if (!offset) {
    return nullptr;
  }
  ::futimens(file.fd(), nullptr);
  return std::make_unique<CachedSplit>(std::move(data), *offset);
}

void ClpDecodeCache::rememberArchive(
    const DecodeCacheKeyInput& input,
    bool empty,
    std::optional<ArchiveTimeRange> range,
    std::vector<CacheReplayColumn> columns,
    const CacheCoverage* coverage) {
  if (coverage &&
      (!coverage->type || coverage->fields.size() != coverage->type->size() ||
       coverage->fields.size() > 32)) {
    coverage = nullptr;
  }
  if ((!empty && !range && nullptr == coverage) ||
      input.query.size() + input.projection.size() > 8192) {
    return;
  }
  auto scope = buildDecodeCacheScope(input);
  if (scope.size() > 8192) {
    return;
  }
  std::optional<CacheCoverage> remembered;
  if (coverage) {
    remembered = *coverage;
  }
  std::lock_guard lock(hintsMutex_);
  auto it = archiveHints_.find(scope);
  if (it == archiveHints_.end()) {
    archiveHints_.set(
        scope,
        ArchiveHints{
            std::move(range),
            {{input.query,
              input.projection,
              empty,
              std::move(columns),
              std::move(remembered)}}});
    return;
  }
  auto& hints = it->second;
  if (range) {
    hints.range = std::move(range);
  }
  for (auto& candidate : hints.entries) {
    if (candidate.query == input.query &&
        candidate.projection == input.projection) {
      candidate.empty = empty;
      if (!columns.empty()) {
        candidate.columns = std::move(columns);
      }
      if (remembered) {
        candidate.coverage = std::move(remembered);
      }
      return;
    }
  }
  if (hints.entries.size() == 4) {
    hints.entries.erase(hints.entries.begin());
  }
  hints.entries.push_back(
      {input.query,
       input.projection,
       empty,
       std::move(columns),
       std::move(remembered)});
}

std::unique_ptr<CachedSplit> ClpDecodeCache::findCovering(
    const DecodeCacheKeyInput& input,
    const CacheCoverage& request) {
  if (input.query.size() + input.projection.size() > 8192 ||
      !request.type || request.fields.size() != request.type->size()) {
    return nullptr;
  }
  const auto scope = buildDecodeCacheScope(input);
  ArchiveHints hints;
  {
    std::lock_guard lock(hintsMutex_);
    auto it = archiveHints_.find(scope);
    if (it == archiveHints_.end()) {
      return nullptr;
    }
    hints = it->second;
  }
  const auto normalize = [&](std::string query) {
    if (hints.range) {
      ClpCachePredicate::normalizeTimeWindow(
          query,
          hints.range->path,
          hints.range->minMillis,
          hints.range->endMillis);
    }
    return query;
  };
  const auto query = normalize(input.query);
  const auto requested = ClpCachePredicate::parse(query);
  for (const auto& old : hints.entries) {
    const bool hasCoverage = old.coverage && old.coverage->type &&
        old.coverage->fields.size() == old.coverage->type->size();
    std::vector<column_index_t> channels;
    if (hasCoverage) {
      for (const auto& field : request.fields) {
        auto it = std::find(
            old.coverage->fields.begin(), old.coverage->fields.end(), field);
        if (it == old.coverage->fields.end()) {
          break;
        }
        channels.push_back(
            static_cast<column_index_t>(
                std::distance(old.coverage->fields.begin(), it)));
      }
      if (!old.empty && channels.size() != request.fields.size()) {
        continue;
      }
    } else if (!old.empty && old.projection != input.projection) {
      continue;
    }
    const auto previous = normalize(old.query);
    const bool equivalent = previous == query;
    std::optional<ClpCacheRowFilter> filter;
    if (!equivalent) {
      if (!requested) {
        continue;
      }
      const auto broader = ClpCachePredicate::parse(previous);
      if (!broader || !requested->implies(*broader)) {
        continue;
      }
      if (!old.empty) {
        filter = ClpCacheRowFilter::bind(*requested, old.columns);
        if (!filter) {
          continue;
        }
      }
    }
    auto key = scope;
    appendDecodeCacheKeyValue(key, old.query);
    appendDecodeCacheKeyValue(key, old.projection);
    auto split = loadFromDisk(key);
    // Hints can outlive a file. Only the verified current payload can prove
    // zero matches. Nonempty pages require every requested column and either
    // an equivalent predicate or a bound filter that selects the requested
    // rows.
    if (!split) {
      continue;
    }
    if (split->empty()) {
      split->covering_ = true;
      split->filter_ = std::move(filter);
      return split;
    }
    if (!equivalent && !filter) {
      continue;
    }
    if (hasCoverage) {
      if (channels.size() != request.fields.size()) {
        continue;
      }
      split->covering_ = true;
      split->selectChannels(old.coverage->type, std::move(channels));
      split->filter_ = std::move(filter);
      return split;
    }
    if (old.projection != input.projection) {
      continue;
    }
    split->covering_ = true;
    split->filter_ = std::move(filter);
    return split;
  }
  return nullptr;
}

std::unique_ptr<CachedSplit> ClpDecodeCache::find(
    const std::string& key,
    const DecodeCacheKeyInput* archive,
    const CacheCoverage* coverage,
    const std::string& legacyKey,
    bool& legacyHit) {
  legacyHit = false;
  std::unique_ptr<CachedSplit> split;
  try {
    ensureDirectory();
    split = loadFromDisk(key);
    if (split) {
      if (archive && (coverage || split->empty())) {
        rememberArchive(*archive, split->empty(), std::nullopt, {}, coverage);
      }
    } else {
      if (!legacyKey.empty()) {
        // Older writers stored columns in query order. Its key certifies
        // that exact layout, but it cannot seed a canonical-layout hint.
        split = loadFromDisk(legacyKey);
        legacyHit = split != nullptr;
      }
      if (!split && archive && coverage) {
        split = findCovering(*archive, *coverage);
      }
    }
  } catch (const std::system_error&) {
    // An unavailable cache does not prevent scanning the source.
  }
  if (split) {
    ++hits_;
  } else {
    ++misses_;
  }
  return split;
}

std::unique_ptr<CachedSplitBuilder> ClpDecodeCache::startCapture(
    std::string key) {
  try {
    ensureDirectory();
    if (slots_.try_acquire()) {
      auto release = folly::makeGuard([&] { slots_.release(); });
      auto capture = std::unique_ptr<CachedSplitBuilder>(new CachedSplitBuilder(
          *this, std::move(key), std::min(options_.entryBytes, capacity())));
      release.dismiss();
      return capture;
    }
  } catch (const std::system_error&) {
    // Retry initialization on the next split.
  }
  return nullptr;
}

bool ClpDecodeCache::insert(const std::string& key, const std::string& data) {
  try {
    auto lock = lockDirectory(directory_);
    const auto budget = capacity();
    if (data.size() <= budget) {
      const auto path = entryPath(key);
      auto usage = readUsage(lock.fd());
      invalidateUsage(lock.fd());
      // Reconcile from disk on replacement, after interruption, or when a limit
      // is reached. A healthy new insert otherwise costs constant time.
      if (!usage || usage->entries >= options_.maxEntries ||
          usage->bytes > budget - data.size() ||
          std::filesystem::exists(path)) {
        DirectoryScan scan(directory_, path);
        evictions_ +=
            scan.evict(budget - data.size(), options_.maxEntries - 1, true);
        usage = scan.usage;
      }
      if (writeAtomically(path, data)) {
        usage->bytes += data.size();
        ++usage->entries;
        saveUsage(lock.fd(), *usage);
        ++inserts_;
        return true;
      }
    }
  } catch (const std::system_error&) {
    // An interrupted publication leaves the usage record invalid.
  }
  ++skips_;
  return false;
}

void ClpDecodeCache::manage(
    const std::string& queryId,
    const std::shared_ptr<memory::MemoryPool>& queryPool,
    uint64_t bytes,
    bool clear,
    bool log) {
  std::lock_guard<std::mutex> queryLock(queryMutex_);
  std::erase_if(
      managedQueries_, [](const auto& item) { return item.second.expired(); });
  if (managedQueries_.contains(queryId)) {
    return;
  }

  try {
    ensureDirectory();
    auto lock = lockDirectory(directory_);
    const uint64_t budget = bytes ? bytes : capacity();
    DirectoryScan scan(directory_);
    if (clear) {
      std::lock_guard hintsLock(hintsMutex_);
      archiveHints_.clear();
    }
    if (clear || bytes) {
      invalidateUsage(lock.fd());
      const auto removed =
          scan.evict(clear ? 0 : budget, clear ? 0 : options_.maxEntries, false);
      if (!clear) {
        evictions_ += removed;
      }
      if (bytes &&
          !writeAtomically(directory_ + "/.capacity", std::to_string(bytes))) {
        LOG(WARNING) << "Cannot persist CLP_DECODE_CACHE capacity in '"
                     << directory_ << "'";
      }
      saveUsage(lock.fd(), scan.usage);
    }
    if (log) {
      LOG(INFO) << "CLP_DECODE_CACHE directory='" << directory_
                << "' capacity_bytes=" << budget
                << " used_bytes=" << scan.usage.bytes
                << " entries=" << scan.usage.entries
                << " usage_known=1 entry_budget="
                << std::min(options_.entryBytes, budget)
                << " disk_hits=" << hits_.load() << " misses=" << misses_.load()
                << " inserts=" << inserts_.load()
                << " evictions=" << evictions_.load()
                << " skips=" << skips_.load() << " aborts=" << aborts_.load();
    }
  } catch (const std::system_error& error) {
    LOG(WARNING) << "Skipping CLP_DECODE_CACHE management for '"
                 << directory_ << "': " << error.what();
    return;
  }
  managedQueries_.emplace(queryId, queryPool);
}

} // namespace facebook::velox::connector::clp
