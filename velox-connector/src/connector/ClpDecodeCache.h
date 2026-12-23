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

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <folly/container/EvictingCacheMap.h>

#include "connector/ClpCacheRowFilter.h"
#include "connector/ClpConfig.h"
#include "connector/ClpDecodeCacheKey.h"
#include "velox/vector/ComplexVector.h"
#include "velox/vector/VectorStream.h"

namespace facebook::velox::connector::clp {

/// Canonical layout metadata remembered for a published archive entry. The
/// pages themselves always come from a validated disk file.
struct CacheCoverage {
  RowTypePtr type;
  std::vector<std::string> fields;
};

/// A single scan's reader over a verified disk entry. Only the current Presto
/// page is materialized, even when the scan requests smaller batches.
class CachedSplit {
 public:
  CachedSplit(std::string data, size_t pagesOffset);

  // Whether the original verified entry contains zero pages.
  bool empty() const {
    return empty_;
  }
  bool covering() const {
    return covering_;
  }
  bool refined() const {
    return filter_.has_value();
  }
  void selectChannels(
      RowTypePtr type,
      std::vector<column_index_t> channels) {
    readType_ = std::move(type);
    channels_ = std::move(channels);
  }

  RowVectorPtr next(
      memory::MemoryPool* pool,
      const RowTypePtr& outputType,
      uint64_t maxRows);

 private:
  // The input stream borrows these bytes and must be destroyed first.
  friend class ClpDecodeCache;
  std::string data_;
  const bool empty_;
  bool covering_{false};
  std::optional<ClpCacheRowFilter> filter_;
  BufferInputStream input_;
  RowTypePtr readType_;
  std::vector<column_index_t> channels_;
  RowVectorPtr page_;
  vector_size_t pageOffset_{0};
};

class ClpDecodeCache;

/// Serializes each output batch immediately. The caller discards the builder
/// if append fails or if the scan ends before reaching the end of the split.
class CachedSplitBuilder {
 public:
  ~CachedSplitBuilder();
  bool empty() const {
    return !serializer_;
  }
  bool append(const RowVectorPtr& batch);
  bool publish();

 private:
  friend class ClpDecodeCache;
  CachedSplitBuilder(
      ClpDecodeCache& cache,
      std::string key,
      uint64_t byteLimit);

  ClpDecodeCache& cache_;
  const std::string key_;
  bool finished_{false};
  const uint64_t byteLimit_;
  std::ostringstream output_;
  std::unique_ptr<BatchVectorSerializer> serializer_;
};

/// Directory-owned cache of decoded split output, modeled on the DuckDB
/// extension's decode cache. Entries are immutable files published by atomic
/// rename under a directory lock, so every worker process sharing the
/// directory can reuse them.
///
/// A split is published only after its reader reached end of archive, so an
/// entry always holds every row the scan produced. Cache failures (unwritable
/// directory, damaged entry) fall back to decoding.
class ClpDecodeCache {
 public:
  using Options = ClpConfig::DecodeCacheOptions;

  ClpDecodeCache(const std::string& catalog, Options options);

  std::unique_ptr<CachedSplit> find(
      const std::string& key,
      const DecodeCacheKeyInput* archive,
      const CacheCoverage* coverage,
      const std::string& legacyKey,
      bool& legacyHit);
  void rememberArchive(
      const DecodeCacheKeyInput& input,
      bool empty,
      std::optional<ArchiveTimeRange> range,
      std::vector<CacheReplayColumn> columns = {},
      const CacheCoverage* coverage = nullptr);
  std::unique_ptr<CachedSplitBuilder> startCapture(std::string key);

  /// Apply the requested operations once for the worker's query context.
  void manage(
      const std::string& queryId,
      const std::shared_ptr<memory::MemoryPool>& queryPool,
      uint64_t capacity,
      bool clear,
      bool log);

 private:
  friend class CachedSplitBuilder;
  bool insert(const std::string& key, const std::string& data);
  void ensureDirectory();
  uint64_t capacity() const;
  std::string entryPath(const std::string& key) const;
  std::unique_ptr<CachedSplit> loadFromDisk(const std::string& key) const;

  struct ArchiveEntry {
    std::string query;
    std::string projection;
    bool empty;
    std::vector<CacheReplayColumn> columns;
    std::optional<CacheCoverage> coverage;
  };
  struct ArchiveHints {
    std::optional<ArchiveTimeRange> range;
    std::vector<ArchiveEntry> entries;
  };
  std::unique_ptr<CachedSplit> findCovering(
      const DecodeCacheKeyInput& input,
      const CacheCoverage& request);
  std::mutex hintsMutex_;
  folly::EvictingCacheMap<std::string, ArchiveHints> archiveHints_{512};

  const Options options_;
  const std::string root_;
  const std::string directory_;
  std::once_flag initialized_;
  std::counting_semaphore<64> slots_;

  std::mutex queryMutex_;
  std::unordered_map<std::string, std::weak_ptr<memory::MemoryPool>>
      managedQueries_;

  std::atomic<uint64_t> hits_{0}, misses_{0}, inserts_{0}, evictions_{0},
      skips_{0}, aborts_{0};
};

} // namespace facebook::velox::connector::clp
