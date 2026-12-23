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

#include "connector/ClpCacheRowFilter.h"

#include <string_utils/string_utils.hpp>
#include <algorithm>
#include "velox/vector/FlatVector.h"

namespace facebook::velox::connector::clp {

std::optional<ClpCacheRowFilter> ClpCacheRowFilter::bind(
    const ClpCachePredicate& predicate,
    const std::vector<CacheReplayColumn>& columns) {
  ClpCacheRowFilter result;
  for (const auto& clause : predicate.clauses) {
    auto& terms = result.clauses_.emplace_back();
    for (const auto& atom : clause) {
      const bool string = atom.kind == ClpCachePredicate::Atom::StringMatch;
      const auto column =
          std::find_if(columns.begin(), columns.end(), [&](const auto& c) {
            return c.field == atom.field &&
                c.type == (string ? TypeKind::VARCHAR : TypeKind::TIMESTAMP);
          });
      // The parser preserves escaped KQL spelling. Decline those patterns
      // until their unescaping is shared with the KQL parser.
      if (column == columns.end() ||
          (string && atom.pattern.find('\\') != std::string::npos)) {
        return std::nullopt;
      }
      auto& term = terms.emplace_back(Term{atom, column->channels});
      if (string) {
        term.atom.pattern =
            ::clp::string_utils::clean_up_wildcard_search_string(atom.pattern);
        // KQL rewrites a bare wildcard to an existence test.
        if (term.atom.pattern == "*") {
          return std::nullopt;
        }
      }
    }
  }
  return result;
}

bool ClpCacheRowFilter::Term::matches(const RowVector& page, vector_size_t row)
    const {
  const BaseVector* value = &page;
  for (auto channel : channels) {
    if (value->isNullAt(row)) {
      return false;
    }
    row = value->wrappedIndex(row);
    value = value->wrappedVector()->as<RowVector>()->childAt(channel).get();
  }
  if (value->isNullAt(row)) {
    return false;
  }
  row = value->wrappedIndex(row);
  value = value->wrappedVector();
  if (atom.kind == ClpCachePredicate::Atom::StringMatch) {
    auto text = value->as<SimpleVector<StringView>>()->valueAt(row);
    return ::clp::string_utils::wildcard_match_unsafe(
        std::string_view(text.data(), text.size()), atom.pattern, true);
  }
  auto time = value->as<SimpleVector<Timestamp>>()->valueAt(row);
  auto bound = Timestamp::fromMillis(atom.epoch);
  return atom.kind == ClpCachePredicate::Atom::AtLeast ? time >= bound
                                                       : time < bound;
}

RowVectorPtr ClpCacheRowFilter::apply(RowVectorPtr page) const {
  auto indices = allocateIndices(page->size(), page->pool());
  auto* selected = indices->asMutable<vector_size_t>();
  vector_size_t count = 0;
  for (vector_size_t row = 0; row < page->size(); ++row) {
    if (std::all_of(clauses_.begin(), clauses_.end(), [&](const auto& clause) {
          return std::any_of(
              clause.begin(), clause.end(), [&](const Term& term) {
                return term.matches(*page, row);
              });
        })) {
      selected[count++] = row;
    }
  }
  if (count == 0) {
    return nullptr;
  }
  if (count == page->size()) {
    return page;
  }
  // Archive pages have non-null root rows. Share their child buffers.
  std::vector<VectorPtr> children;
  for (const auto& child : page->children()) {
    children.push_back(
        BaseVector::wrapInDictionary(nullptr, indices, count, child));
  }
  return std::make_shared<RowVector>(
      page->pool(), page->type(), nullptr, count, std::move(children));
}

} // namespace facebook::velox::connector::clp
