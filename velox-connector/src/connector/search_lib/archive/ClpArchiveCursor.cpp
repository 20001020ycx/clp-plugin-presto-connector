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

#include <glog/logging.h>
#include <span>
#include <unordered_map>

#include "clp_s/ArchiveReader.hpp"
#include "clp_s/SchemaReader.hpp"
#include "clp_s/SingleFileArchiveDefs.hpp"
#include "clp_s/search/EvaluateTimestampIndex.hpp"
#include "clp_s/search/Projection.hpp"
#include "clp_s/search/QueryRunner.hpp"
#include "clp_s/search/ast/EmptyExpr.hpp"
#include "clp_s/search/ast/FilterExpr.hpp"
#include "clp_s/search/ast/SearchUtils.hpp"
#include "clp_s/search/ast/SetTimestampLiteralPrecision.hpp"
#include "clp_s/search/ast/TimestampLiteral.hpp"
#include "connector/ClpColumnHandle.h"
#include "connector/search_lib/archive/ClpArchiveCursor.h"
#include "connector/search_lib/archive/ClpArchiveJsonStringVectorLoader.h"
#include "connector/search_lib/archive/ClpArchiveVectorLoader.h"

using namespace clp_s;
using namespace clp_s::search;
using namespace clp_s::search::ast;

namespace facebook::velox::connector::clp::search_lib {
namespace {
/// Before archive format v0.5.0, clp-s stored timestamps as DateString,
/// Integer, or Float. Since v0.5.0, it uses a dedicated Timestamp type.
/// We retain numeric matching only for backward compatibility with older
/// archives.
void restrictTimestampFilters(Expression& expr) {
  if (auto* const filter{dynamic_cast<FilterExpr*>(&expr)}) {
    if (std::dynamic_pointer_cast<TimestampLiteral>(filter->get_operand())) {
      filter->get_column()->set_matching_type(LiteralType::TimestampT);
    }
    return;
  }
  for (auto const& child : expr.get_op_list()) {
    restrictTimestampFilters(dynamic_cast<Expression&>(*child));
  }
}

/// Resolves projected readers for each schema table independently of filter
/// preparation, which can skip reader initialization for constant predicates.
/// `SchemaReader` only exposes its ordered column map via `FilterClass::init`.
class ProjectedColumnResolver final : public clp_s::FilterClass {
 public:
  ProjectedColumnResolver(
      std::span<std::vector<int32_t> const> nodeIds,
      std::span<clp_s::BaseColumnReader*> readers)
      : nodeIds_{nodeIds}, readers_{readers} {}

  void init(
      clp_s::SchemaReader*,
      std::vector<clp_s::BaseColumnReader*> const&) override {}

  void init(
      clp_s::SchemaReader*,
      std::unordered_map<int32_t, clp_s::BaseColumnReader*> const& columnMap)
      override {
    for (size_t i{0}; i < nodeIds_.size(); ++i) {
      readers_[i] = nullptr;
      for (auto const nodeId : nodeIds_[i]) {
        if (auto const it{columnMap.find(nodeId)}; columnMap.end() != it) {
          readers_[i] = it->second;
          break;
        }
      }
    }
  }

  bool filter(uint64_t) override {
    return true;
  }

 private:
  std::span<std::vector<int32_t> const> nodeIds_;
  std::span<clp_s::BaseColumnReader*> readers_;
};
} // namespace

ClpArchiveCursor::ClpArchiveCursor(
    clp_s::InputSource inputSource,
    std::string_view splitPath)
    : BaseClpCursor(inputSource, splitPath),
      filteredRowIndices_(std::make_shared<std::vector<uint64_t>>()) {}

ClpArchiveCursor::~ClpArchiveCursor() = default;

uint64_t ClpArchiveCursor::fetchNext(uint64_t numRows) {
  filteredRowIndices_->clear();
  projectedColumnIndex_ = 0;
  columnIndex_ = 0;

  if (0 == numRows || ErrorCode::Success != errorCode_) {
    return 0;
  }

  if (false == currentSplitLoaded_) {
    errorCode_ = loadSplit();
    if (ErrorCode::Success != errorCode_) {
      return 0;
    }
  }

  while (currentSchemaIndex_ < matchedSchemas_.size()) {
    if (nullptr == filter_) {
      auto const schemaId{matchedSchemas_[currentSchemaIndex_]};
      if (EvaluatedValue::False == queryRunner_->schema_init(schemaId)) {
        ++currentSchemaIndex_;
        errorCode_ = ErrorCode::DictionaryNotFound;
        continue;
      }

      schemaReader_ = &archiveReader_->read_schema_table(schemaId, false, false);
      filter_ = &queryRunner_->prepare_filter(*schemaReader_);
      curMessage_ = 0;
      ProjectedColumnResolver resolver{projectedNodeIds_, projectedColumns_};
      schemaReader_->initialize_filter_with_column_map(resolver);
      errorCode_ = ErrorCode::Success;
    }

    auto const firstMessage{curMessage_};
    auto const numMessages{schemaReader_->get_num_messages()};
    while (curMessage_ < numMessages && filteredRowIndices_->size() < numRows) {
      if (filter_->filter(curMessage_)) {
        filteredRowIndices_->push_back(curMessage_);
      }
      ++curMessage_;
    }
    if (false == filteredRowIndices_->empty()) {
      return curMessage_ - firstMessage;
    }

    ++currentSchemaIndex_;
    filter_ = nullptr;
  }

  return 0;
}

size_t ClpArchiveCursor::getNumFilteredRows() const {
  return filteredRowIndices_->size();
}

VectorPtr ClpArchiveCursor::createVector(
    memory::MemoryPool* pool,
    const TypePtr& vectorType,
    size_t vectorSize) {
  VELOX_CHECK_EQ(
      projectedColumns_.size() + jsonStringColumnIndices_.size(),
      outputColumns_.size(),
      "Projected columns size {} does not match fields size {}",
      projectedColumns_.size(),
      outputColumns_.size());
  return createVectorHelper(pool, vectorType, vectorSize);
}

ErrorCode ClpArchiveCursor::loadSplit() {
  auto networkAuthOption = inputSource_ == InputSource::Filesystem
      ? NetworkAuthOption{.method = AuthMethod::None}
      : NetworkAuthOption{.method = AuthMethod::S3PresignedUrlV4};

  try {
    archiveReader_ = std::make_shared<ArchiveReader>(
        get_path_object_for_raw_path(splitPath_),
        ArchiveReader::Options{.network_auth = networkAuthOption});
  } catch (std::exception& e) {
    VLOG(2) << "Failed to open archive file: " << e.what();
    return ErrorCode::InternalError;
  }

  auto timestampDict = archiveReader_->get_timestamp_dictionary();
  auto schemaTree = archiveReader_->get_schema_tree();

  auto const legacyTimestamps{archiveReader_->has_deprecated_timestamp_format()};
  if (false == legacyTimestamps) {
    restrictTimestampFilters(*expr_);
  }
  auto const defaultTimestampPrecision{
      legacyTimestamps ? TimestampLiteral::Precision::Milliseconds
                       : TimestampLiteral::Precision::Nanoseconds};
  SetTimestampLiteralPrecision timestampPrecisionPass{
      defaultTimestampPrecision};
  expr_ = timestampPrecisionPass.run(expr_);

  EvaluateTimestampIndex timestampIndex(timestampDict);
  if (clp_s::EvaluatedValue::False == timestampIndex.run(expr_)) {
    VLOG(2) << "No matching timestamp ranges for query '" << query_ << "'";
    return ErrorCode::InvalidTimestampRange;
  }

  schemaMatch_ =
      std::make_shared<SchemaMatch>(archiveReader_, /*case_sensitive=*/true);
  if (expr_ = schemaMatch_->run(expr_);
      std::dynamic_pointer_cast<EmptyExpr>(expr_)) {
    VLOG(2) << "No matching schemas for query '" << query_ << "'";
    return ErrorCode::SchemaNotFound;
  }

  projectedNodeIds_.clear();
  try {
    for (size_t i = 0; i < outputColumns_.size(); i++) {
      auto const& column = outputColumns_[i];
      if (ClpColumnHandle::jsonStringColumnName_ == column.name) {
        jsonStringColumnIndices_.insert(i);
        continue;
      }
      std::vector<std::string> descriptorTokens;
      std::string descriptorNamespace;
      if (false ==
          tokenize_column_descriptor(
              column.name, descriptorTokens, descriptorNamespace)) {
        VLOG(2) << "Can not tokenize invalid column: '" << column.name << "'";
        return ErrorCode::InternalError;
      }

      auto columnDescriptor = ColumnDescriptor::create_from_escaped_tokens(
          descriptorTokens, descriptorNamespace);
      switch (column.type) {
        case ColumnType::String:
          columnDescriptor->set_matching_types(LiteralType::StringT);
          break;
        case ColumnType::Integer:
          columnDescriptor->set_matching_types(LiteralType::IntegerT);
          break;
        case ColumnType::Float:
          columnDescriptor->set_matching_types(LiteralType::FloatT);
          break;
        case ColumnType::Boolean:
          columnDescriptor->set_matching_types(LiteralType::BooleanT);
          break;
        case ColumnType::Array:
          columnDescriptor->set_matching_types(LiteralType::ArrayT);
          break;
        case ColumnType::Timestamp:
          // Before v0.5.0, timestamp keys could be stored as ordinary numbers.
          columnDescriptor->set_matching_types(
              legacyTimestamps ? LiteralType::TimestampT | cIntegralTypes
                               : LiteralType::TimestampT);
          break;
        default:
          break;
      }

      // `Projection` doesn't expose which nodes each of its columns matched, so
      // resolve each column with its own `Projection` to learn which nodes
      // that column matched.
      Projection columnProjection{Projection::Mode::Explicit};
      columnProjection.add_column(columnDescriptor);
      columnProjection.resolve_columns(*schemaTree);
      auto& nodeIds = projectedNodeIds_.emplace_back();
      for (auto const& node : schemaTree->get_nodes()) {
        if (columnProjection.matches_node(node.get_id())) {
          nodeIds.push_back(node.get_id());
        }
      }
    }
  } catch (TraceableException& e) {
    VLOG(2) << e.what();
    return ErrorCode::InternalError;
  }

  if (auto const result = archiveReader_->read_metadata(); result.has_error()) {
    VLOG(2) << "Failed to read archive metadata: " << result.error().message();
    return ErrorCode::InternalError;
  }

  matchedSchemas_.clear();
  for (auto schemaId : archiveReader_->get_schema_ids()) {
    if (schemaMatch_->schema_matched(schemaId)) {
      matchedSchemas_.push_back(schemaId);
    }
  }

  if (matchedSchemas_.empty()) {
    return ErrorCode::SchemaNotFound;
  }

  EvaluateTimestampIndex timestamp_index(timestampDict);
  if (EvaluatedValue::False == timestamp_index.run(expr_)) {
    VLOG(2) << "No matching timestamp ranges for query '" << query_ << "'";
    return ErrorCode::InvalidTimestampRange;
  }

  currentSchemaIndex_ = 0;
  filter_ = nullptr;
  projectedColumns_.resize(projectedNodeIds_.size());

  archiveReader_->open_packed_streams();
  currentSplitLoaded_ = true;
  queryRunner_ = std::make_unique<clp_s::search::QueryRunner>(
      schemaMatch_, expr_, archiveReader_, /*ignore_case=*/false);
  queryRunner_->global_init();
  return ErrorCode::Success;
}

VectorPtr ClpArchiveCursor::createVectorHelper(
    memory::MemoryPool* pool,
    const TypePtr& vectorType,
    size_t vectorSize) {
  if (vectorType->kind() == TypeKind::ROW) {
    auto& rowType = vectorType->as<TypeKind::ROW>();
    const uint32_t numChildren = rowType.size();
    std::vector<VectorPtr> children;
    children.reserve(numChildren);

    for (uint32_t i = 0; i < numChildren; ++i) {
      children.push_back(
          createVectorHelper(pool, rowType.childAt(i), vectorSize));
    }
    return std::make_shared<RowVector>(
        pool, vectorType, nullptr, vectorSize, std::move(children));
  }
  auto vector = BaseVector::create(vectorType, vectorSize, pool);
  vector->setNulls(allocateNulls(vectorSize, pool, bits::kNull));

  if (jsonStringColumnIndices_.contains(columnIndex_)) {
    ++columnIndex_;
    return std::make_shared<LazyVector>(
        pool,
        vectorType,
        vectorSize,
        std::make_unique<ClpArchiveJsonStringVectorLoader>(
            schemaReader_, filteredRowIndices_),
        std::move(vector));
  }

  VELOX_CHECK_LT(
      projectedColumnIndex_,
      projectedColumns_.size(),
      "Projected column index out of bounds");
  auto* projectedColumn = projectedColumns_[projectedColumnIndex_];
  auto projectedType = outputColumns_[columnIndex_].type;
  projectedColumnIndex_++;
  columnIndex_++;
  return std::make_shared<LazyVector>(
      pool,
      vectorType,
      vectorSize,
      std::make_unique<ClpArchiveVectorLoader>(
          projectedColumn, projectedType, filteredRowIndices_),
      std::move(vector));
}

} // namespace facebook::velox::connector::clp::search_lib
