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

#include <cstdint>
#include <memory>
#include <string>

namespace facebook::velox::config {
class ConfigBase;
} // namespace facebook::velox::config

namespace facebook::velox::connector::clp {

class ClpS3AuthProviderBase;

class ClpConfig {
 public:
  enum class S3AuthProvider {
    kClpPackage,
    kDefault,
  };

  enum class StorageType {
    kFs,
    kS3,
  };

  /// Directory-backed cache of decoded split rows; see `ClpDecodeCache`.
  struct DecodeCacheOptions {
    bool enabled{true};
    bool managementEnabled{false};
    /// Empty resolves to <TMPDIR or /tmp>/clp_decode_cache.
    std::string directory;
    /// Total bytes on disk across all processes using the directory.
    uint64_t capacityBytes{512ULL << 20};
    /// Maximum size per entry and per-capture builder budget.
    uint64_t entryBytes{4ULL << 20};
    /// Maximum published entries across all processes using the directory.
    uint64_t maxEntries{65536};
    /// Maximum simultaneous captures per worker.
    uint32_t maxConcurrentCaptures{16};
  };

  static constexpr const char* kAuthProvider = "clp.s3-auth-provider";
  static constexpr const char* kStorageType = "clp.storage-type";
  /// Whether to write one line per split, with its scan metrics, to the
  /// worker's log. Off by default.
  static constexpr const char* kLogSplitStats = "clp.log-split-stats";

  /// Decoded-row cache. `clp.decode-cache` is the directory budget in bytes,
  /// `clp.decode-cache-entry-bytes` caps one split's entry, and
  /// `clp.decode-cache-dir` defaults to `<TMPDIR or /tmp>/clp_decode_cache`.
  static constexpr const char* kDecodeCacheEnabled =
      "clp.decode-cache-enabled";
  static constexpr const char* kDecodeCache = "clp.decode-cache";
  static constexpr const char* kDecodeCacheEntryBytes =
      "clp.decode-cache-entry-bytes";
  static constexpr const char* kDecodeCacheMaxEntries =
      "clp.decode-cache-max-entries";
  static constexpr const char* kDecodeCacheManagementEnabled =
      "clp.decode-cache-management-enabled";
  static constexpr const char* kDecodeCacheDir = "clp.decode-cache-dir";
  static constexpr const char* kDecodeCacheConcurrentCaptures =
      "clp.decode-cache-concurrent-captures";

  static constexpr const char* kDecodeCacheBytesSession =
      "decode_cache_bytes";
  static constexpr const char* kDecodeCacheClearSession =
      "decode_cache_clear";
  static constexpr const char* kDecodeCacheEnabledSession =
      "decode_cache_enabled";
  static constexpr const char* kDecodeCacheStatsSession =
      "decode_cache_stats";

  explicit ClpConfig(std::shared_ptr<const config::ConfigBase> config);

  [[nodiscard]] const std::shared_ptr<const config::ConfigBase>& config()
      const {
    return config_;
  }

  StorageType storageType() const;
  std::shared_ptr<ClpS3AuthProviderBase> s3AuthProvider() const;
  bool logSplitStats() const;
  const DecodeCacheOptions& decodeCache() const;

 private:
  std::shared_ptr<const config::ConfigBase> config_;
  std::shared_ptr<ClpS3AuthProviderBase> s3AuthProvider_;
  StorageType storageType_;
  bool logSplitStats_{false};
  DecodeCacheOptions decodeCache_;
};

} // namespace facebook::velox::connector::clp
