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
#include <unordered_set>
#include <vector>

#include "connector/search_lib/BaseClpCursor.h"

namespace clp_s {
class ArchiveReader;
class BaseColumnReader;
class FilterClass;
class SchemaReader;
} // namespace clp_s

namespace clp_s::search {
class QueryRunner;
class SchemaMatch;
} // namespace clp_s::search

namespace facebook::velox::connector::clp::search_lib {

/// A query execution implementation that manages the lifecycle of a query on a
/// CLP-S archive.
class ClpArchiveCursor final : public BaseClpCursor {
 public:
  explicit ClpArchiveCursor(
      clp_s::InputSource inputSource,
      std::string_view splitPath);
  ~ClpArchiveCursor() override;

  uint64_t fetchNext(uint64_t numRows) override;

  size_t getNumFilteredRows() const override;

  VectorPtr createVector(
      memory::MemoryPool* pool,
      const TypePtr& vectorType,
      size_t vectorSize) override;

 protected:
  ErrorCode loadSplit() override;

 private:
  std::shared_ptr<clp_s::ArchiveReader> archiveReader_;
  clp_s::SchemaReader* schemaReader_{nullptr};
  size_t currentSchemaIndex_{0};
  std::shared_ptr<std::vector<uint64_t>> filteredRowIndices_;
  std::vector<int32_t> matchedSchemas_;
  std::unique_ptr<clp_s::search::QueryRunner> queryRunner_;
  /// Owned by `queryRunner_` until the next `prepare_filter` call. Null when
  /// the next schema table still needs to be loaded.
  clp_s::FilterClass* filter_{nullptr};
  uint64_t curMessage_{0};
  /// For each projected column, the IDs of the schema tree nodes it matches.
  std::vector<std::vector<int32_t>> projectedNodeIds_;
  /// For each projected column, its reader in the current schema table, or
  /// nullptr if the table has no matching column.
  std::vector<clp_s::BaseColumnReader*> projectedColumns_;
  size_t columnIndex_{0};
  size_t projectedColumnIndex_{0};
  std::unordered_set<size_t> jsonStringColumnIndices_;
  std::shared_ptr<clp_s::search::SchemaMatch> schemaMatch_;

  VectorPtr createVectorHelper(
      memory::MemoryPool* pool,
      const TypePtr& vectorType,
      size_t vectorSize);
};

} // namespace facebook::velox::connector::clp::search_lib
