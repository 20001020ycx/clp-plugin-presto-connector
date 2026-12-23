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
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace facebook::velox::connector::clp {

// Bounds certified by the immutable archive's authoritative timestamp
// dictionary.
struct ArchiveTimeRange {
  std::string path;
  int64_t minMillis;
  int64_t endMillis; // exclusive
};

// Recognizes the connector's positive string matches and epoch-millisecond
// bounds, in conjunctions of disjunctions. Other KQL requires an exact
// predicate.
struct ClpCachePredicate {
  struct Atom {
    enum Kind { StringMatch, AtLeast, Before } kind;
    std::string field;
    std::string pattern;
    int64_t epoch{0};
    size_t literalOffset{0};
    size_t literalLength{0};
    bool implies(const Atom& other) const;
  };
  std::vector<std::vector<Atom>> clauses;

  static std::optional<ClpCachePredicate> parse(std::string_view kql);
  // Clip only the key's timestamp literals. Keep the exact KQL for execution
  // and leave unsupported expressions and comparisons on other fields
  // untouched.
  static void normalizeTimeWindow(
      std::string& kql,
      std::string_view path,
      int64_t minMillis,
      int64_t endMillis);
  bool implies(const ClpCachePredicate& broader) const;
};

} // namespace facebook::velox::connector::clp
