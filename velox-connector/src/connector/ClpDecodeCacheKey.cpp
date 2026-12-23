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

#include "connector/ClpDecodeCacheKey.h"

#include <sys/stat.h>

namespace facebook::velox::connector::clp {

namespace {

/// Bumped when the cached row representation or the meaning of the key
/// changes, so that entries written by an older worker are never replayed.
constexpr std::string_view kKeyVersion = "clp-oss-decode-cache-v1";

constexpr char kSeparator = ';';

void appendNumber(std::string& key, uint64_t value) {
  appendDecodeCacheKeyValue(key, std::to_string(value));
}

} // namespace

void appendDecodeCacheKeyValue(std::string& key, std::string_view value) {
  key += std::to_string(value.size());
  key += ':';
  key += value;
  key += kSeparator;
}

std::string buildDecodeCacheScope(const DecodeCacheKeyInput& input) {
  std::string key;
  appendDecodeCacheKeyValue(key, kKeyVersion);
  appendDecodeCacheKeyValue(key, input.catalog);
  appendDecodeCacheKeyValue(key, input.splitKind);
  appendDecodeCacheKeyValue(key, input.path);
  appendDecodeCacheKeyValue(key, input.fileIdentity);
  return key;
}

std::string buildDecodeCacheKey(const DecodeCacheKeyInput& input) {
  auto key = buildDecodeCacheScope(input);
  appendDecodeCacheKeyValue(key, input.query);
  appendDecodeCacheKeyValue(key, input.projection);
  return key;
}

std::string decodeCacheFileIdentity(const std::string& path) {
  struct stat status;
  if (0 != ::stat(path.c_str(), &status) || !S_ISREG(status.st_mode)) {
    return {};
  }
  std::string identity;
  appendNumber(identity, static_cast<uint64_t>(status.st_dev));
  appendNumber(identity, static_cast<uint64_t>(status.st_ino));
  appendNumber(identity, static_cast<uint64_t>(status.st_size));
  appendNumber(identity, static_cast<uint64_t>(status.st_mtim.tv_sec));
  appendNumber(identity, static_cast<uint64_t>(status.st_mtim.tv_nsec));
  appendNumber(identity, static_cast<uint64_t>(status.st_ctim.tv_sec));
  appendNumber(identity, static_cast<uint64_t>(status.st_ctim.tv_nsec));
  return identity;
}

} // namespace facebook::velox::connector::clp
