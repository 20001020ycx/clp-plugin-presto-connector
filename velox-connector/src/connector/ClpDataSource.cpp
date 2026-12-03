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

#include <optional>
#include <utility>

#include "connector/ClpColumnHandle.h"
#include "connector/ClpConnectorSplit.h"
#include "connector/ClpDataSource.h"
#include "connector/ClpDecodeCache.h"
#include "connector/ClpDecodeCacheKey.h"
#include "connector/ClpTableHandle.h"
#include "connector/search_lib/ClpS3AuthProviderBase.h"
#include "connector/search_lib/archive/ClpArchiveCursor.h"
#include "connector/search_lib/ir/ClpIrCursor.h"
#include "velox/vector/FlatVector.h"

namespace facebook::velox::connector::clp {

ClpDataSource::ClpDataSource(
    const RowTypePtr& outputType,
    const ConnectorTableHandlePtr& tableHandle,
    const connector::ColumnHandleMap& columnHandles,
    velox::memory::MemoryPool* pool,
    std::shared_ptr<const ClpConfig>& clpConfig,
    std::shared_ptr<ClpDecodeCache> decodeCache)
    : pool_(pool), outputType_(outputType), decodeCache_(std::move(decodeCache)) {
  auto clpTableHandle =
      std::dynamic_pointer_cast<const ClpTableHandle>(tableHandle);
  storageType_ = clpConfig->storageType();
  s3AuthProvider_ = clpConfig->s3AuthProvider();

  for (const auto& outputName : outputType->names()) {
    auto columnHandle = columnHandles.find(outputName);
    VELOX_CHECK(
        columnHandle != columnHandles.end(),
        "ColumnHandle not found for output name: {}",
        outputName);
    auto clpColumnHandle =
        std::dynamic_pointer_cast<const ClpColumnHandle>(columnHandle->second);
    VELOX_CHECK_NOT_NULL(
        clpColumnHandle,
        "ColumnHandle must be an instance of ClpColumnHandle for output name: {}",
        outputName);
    auto columnName = clpColumnHandle->originalColumnName();
    auto columnType = clpColumnHandle->columnType();
    addFieldsRecursively(columnType, columnName);
  }
}

void ClpDataSource::addFieldsRecursively(
    const TypePtr& columnType,
    const std::string& parentName) {
  if (columnType->kind() == TypeKind::ROW) {
    const auto& rowType = columnType->asRow();
    for (uint32_t i = 0; i < rowType.size(); ++i) {
      const auto& childType = rowType.childAt(i);
      const auto childName = parentName + "." + rowType.nameOf(i);
      addFieldsRecursively(childType, childName);
    }
  } else {
    search_lib::ColumnType clpColumnType = search_lib::ColumnType::Unknown;
    switch (columnType->kind()) {
      case TypeKind::BOOLEAN:
        clpColumnType = search_lib::ColumnType::Boolean;
        break;
      case TypeKind::INTEGER:
      case TypeKind::BIGINT:
      case TypeKind::SMALLINT:
      case TypeKind::TINYINT:
        clpColumnType = search_lib::ColumnType::Integer;
        break;
      case TypeKind::DOUBLE:
      case TypeKind::REAL:
        clpColumnType = search_lib::ColumnType::Float;
        break;
      case TypeKind::VARCHAR:
        clpColumnType = search_lib::ColumnType::String;
        break;
      case TypeKind::ARRAY:
        clpColumnType = search_lib::ColumnType::Array;
        break;
      case TypeKind::TIMESTAMP:
        clpColumnType = search_lib::ColumnType::Timestamp;
        break;
      default:
        VELOX_USER_FAIL("Type not supported: {}", columnType->name());
    }
    fields_.emplace_back(search_lib::Field{clpColumnType, parentName});
  }
}

ClpDataSource::~ClpDataSource() = default;

std::unordered_map<std::string, RuntimeMetric>
ClpDataSource::getRuntimeStats() {
  if (!decodeCache_) {
    return {};
  }
  return {
      {"clp.decodeCache.hits", RuntimeMetric(cacheHits_)},
      {"clp.decodeCache.misses", RuntimeMetric(cacheMisses_)},
      {"clp.decodeCache.inserts", RuntimeMetric(cacheInserts_)},
      {"clp.decodeCache.abortedCaptures", RuntimeMetric(cacheAborts_)}};
}

std::string ClpDataSource::cacheProjection() const {
  std::string projection;
  for (const auto& field : fields_) {
    appendDecodeCacheKeyValue(
        projection, std::to_string(static_cast<int>(field.type)));
    appendDecodeCacheKeyValue(projection, field.name);
  }
  appendDecodeCacheKeyValue(projection, outputType_->toString());
  return projection;
}

void ClpDataSource::addSplit(std::shared_ptr<ConnectorSplit> split) {
  auto clpSplit = std::dynamic_pointer_cast<ClpConnectorSplit>(split);

  cacheAborts_ += static_cast<bool>(cacheBuilder_);
  cacheBuilder_.reset();
  cursor_.reset();
  cachedSplit_.reset();
  pendingCacheKey_.clear();

  std::string splitPath = clpSplit->path_;
  clp_s::InputSource inputSource;
  if (ClpConfig::StorageType::kFs == storageType_) {
    inputSource = clp_s::InputSource::Filesystem;
  } else if (ClpConfig::StorageType::kS3 == storageType_) {
    inputSource = clp_s::InputSource::Network;
    splitPath = s3AuthProvider_->constructS3Url(clpSplit->path_);
  } else {
    VELOX_UNREACHABLE();
  }

  const std::string query = clpSplit->kqlQuery_ && !clpSplit->kqlQuery_->empty()
      ? *clpSplit->kqlQuery_
      : "*";
  if (decodeCache_ && clpSplit->cacheable) {
    const bool local = storageType_ == ClpConfig::StorageType::kFs;
    auto identity = local ? decodeCacheFileIdentity(splitPath) : std::string{};
    if (!local || !identity.empty()) {
      pendingCacheKey_ = buildDecodeCacheKey({
          .catalog = clpSplit->connectorId,
          .splitKind = std::to_string(static_cast<int>(clpSplit->type_)),
          .path = splitPath,
          .fileIdentity = std::move(identity),
          .query = query,
          .projection = cacheProjection()});
      cachedSplit_ = decodeCache_->find(pendingCacheKey_);
      if (cachedSplit_) {
        pendingCacheKey_.clear();
        ++cacheHits_;
        return;
      }
      ++cacheMisses_;
    }
  }

  if (ClpConnectorSplit::SplitType::kArchive == clpSplit->type_) {
    cursor_ =
        std::make_unique<search_lib::ClpArchiveCursor>(inputSource, splitPath);
  } else if (ClpConnectorSplit::SplitType::kIr == clpSplit->type_) {
    cursor_ =
        std::make_unique<search_lib::ClpIrCursor>(inputSource, splitPath, true);
  } else {
    VELOX_UNSUPPORTED(
        "Unsupported split type: {}", static_cast<int>(clpSplit->type_));
  }

  cursor_->executeQuery(query, fields_);
}

std::optional<RowVectorPtr> ClpDataSource::next(
    uint64_t size,
    ContinueFuture& future) {
  if (cachedSplit_) {
    auto rows = cachedSplit_->next(pool_, outputType_, size);
    if (rows) {
      completedRows_ += rows->size();
    }
    return rows;
  }

  // Capture starts lazily, when the split actually begins scanning, so that
  // admission reflects the splits in flight rather than every split the
  // operator created up front.
  if (!pendingCacheKey_.empty()) {
    cacheBuilder_ =
        decodeCache_->startCapture(std::exchange(pendingCacheKey_, {}));
  }

  auto rowsScanned = cursor_->fetchNext(size);
  auto rowsFiltered = cursor_->getNumFilteredRows();
  if (rowsFiltered == 0) {
    if (cacheBuilder_) {
      if (cursor_->finishedSplit()) {
        cacheInserts_ += cacheBuilder_->publish();
      } else {
        ++cacheAborts_;
      }
      cacheBuilder_.reset();
    }
    return nullptr;
  }
  completedRows_ += rowsScanned;
  auto rows = std::dynamic_pointer_cast<RowVector>(
      cursor_->createVector(pool_, outputType_, rowsFiltered));
  if (cacheBuilder_ && !cacheBuilder_->append(rows)) {
    ++cacheAborts_;
    cacheBuilder_.reset();
  }
  return rows;
}

} // namespace facebook::velox::connector::clp
