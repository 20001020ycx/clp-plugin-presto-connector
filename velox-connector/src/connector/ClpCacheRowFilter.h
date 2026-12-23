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

#include "connector/ClpCachePredicate.h"
#include "velox/vector/ComplexVector.h"

namespace facebook::velox::connector::clp {

/// A projected leaf whose value represents the complete scalar KQL path in
/// this archive. Channels are physical child positions, independent of aliases.
struct CacheReplayColumn {
  std::string field;
  std::vector<column_index_t> channels;
  TypeKind type;
};

class ClpCacheRowFilter {
 public:
  static std::optional<ClpCacheRowFilter> bind(
      const ClpCachePredicate& predicate,
      const std::vector<CacheReplayColumn>& columns);
  RowVectorPtr apply(RowVectorPtr page) const;

 private:
  struct Term {
    ClpCachePredicate::Atom atom;
    std::vector<column_index_t> channels;
    bool matches(const RowVector& page, vector_size_t row) const;
  };
  std::vector<std::vector<Term>> clauses_;
};

} // namespace facebook::velox::connector::clp
