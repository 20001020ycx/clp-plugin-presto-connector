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

// Free of Velox so that key construction can be unit-tested without the Presto
// worker.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace facebook::velox::connector::clp {

/// Everything that determines the decoded rows of one split: the split (path,
/// and for local files the identity of the file the path resolves to), the
/// effective query, and the projected fields.
struct DecodeCacheKeyInput {
  std::string catalog;
  std::string splitKind;
  std::string path;
  std::string fileIdentity;
  std::string query;
  std::string projection;
};

/// Appends `value` in the length-prefixed form the key uses. Exposed so that
/// callers can build a projection signature with the same encoding.
void appendDecodeCacheKeyValue(std::string& key, std::string_view value);

/// The catalog and immutable split identity used to scope cross-query hints.
std::string buildDecodeCacheScope(const DecodeCacheKeyInput& input);

/// Builds an unambiguous key. Every variable-length field is length-prefixed,
/// so distinct inputs never share a key.
std::string buildDecodeCacheKey(const DecodeCacheKeyInput& input);

/// Identifies the file `path` resolves to now: device, inode, size, and
/// modification/change times. Returns an empty string for directories and inaccessible paths.
std::string decodeCacheFileIdentity(const std::string& path);

} // namespace facebook::velox::connector::clp
