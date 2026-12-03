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

#include <optional>
#include <string>
#include <string_view>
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

namespace {

using search_lib::ScanMetricUnit;
using search_lib::ScanPhase;
using search_lib::ScanPhaseTimer;

RuntimeCounter::Unit toVeloxUnit(ScanMetricUnit unit) {
  switch (unit) {
    case ScanMetricUnit::kNanos:
      return RuntimeCounter::Unit::kNanos;
    case ScanMetricUnit::kBytes:
      return RuntimeCounter::Unit::kBytes;
    case ScanMetricUnit::kNone:
    default:
      return RuntimeCounter::Unit::kNone;
  }
}

/// @return `value` as the contents of a JSON string.
std::string escapeJson(std::string_view value) {
  std::string escaped;
  escaped.reserve(value.size());
  for (char const c : value) {
    if ('"' == c || '\\' == c) {
      escaped.push_back('\\');
    }
    escaped.push_back(c);
  }
  return escaped;
}

} // namespace

ClpDataSource::ClpDataSource(
    const RowTypePtr& outputType,
    const ConnectorTableHandlePtr& tableHandle,
    const connector::ColumnHandleMap& columnHandles,
    velox::memory::MemoryPool* pool,
    std::shared_ptr<const ClpConfig>& clpConfig,
    std::shared_ptr<ClpDecodeCache> decodeCache,
    std::string scanLabel)
    : pool_(pool),
      outputType_(outputType),
      scanStats_(std::make_shared<search_lib::ClpScanStats>()),
      logSplitStats_(clpConfig->logSplitStats()),
      scanLabel_(std::move(scanLabel)),
      decodeCache_(std::move(decodeCache)) {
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

ClpDataSource::~ClpDataSource() {
  // A split that the scan abandoned, for example once the query had enough
  // rows. The TableScan took its last snapshot of the metrics before this, so
  // this close reaches only the per-split log.
  finishSplit();
}

uint64_t ClpDataSource::getCompletedBytes() {
  return scanStats_->bytesConsumed();
}

std::unordered_map<std::string, RuntimeMetric>
ClpDataSource::getRuntimeStats() {
  std::unordered_map<std::string, RuntimeMetric> result;
  for (auto const& [name, metric] : scanStats_->metrics()) {
    RuntimeMetric runtimeMetric(toVeloxUnit(metric.unit));
    runtimeMetric.sum = metric.sum;
    runtimeMetric.count = metric.count;
    runtimeMetric.min = metric.min;
    runtimeMetric.max = metric.max;
    result.emplace(name, runtimeMetric);
  }
  if (decodeCache_) {
    result.emplace("clp.decodeCache.hits", RuntimeMetric(cacheHits_));
    result.emplace("clp.decodeCache.misses", RuntimeMetric(cacheMisses_));
    result.emplace("clp.decodeCache.inserts", RuntimeMetric(cacheInserts_));
    result.emplace(
        "clp.decodeCache.abortedCaptures", RuntimeMetric(cacheAborts_));
  }
  return result;
}

void ClpDataSource::finishSplit() {
  if (nullptr != cursor_) {
    ScanPhaseTimer timer(scanStats_.get(), ScanPhase::kCloseArchive);
    cursor_.reset();
  }
  cachedSplit_.reset();
  if (false == scanStats_->splitOpen()) {
    return;
  }
  if (logSplitStats_) {
    LOG(INFO) << "CLP split stats {\"scan\":\"" << escapeJson(scanLabel_)
              << "\",\"path\":\"" << escapeJson(splitPath_) << "\","
              << (nullptr == splitCache_
                      ? std::string{}
                      : std::string("\"cache\":\"") + splitCache_ + "\",")
              << "\"metrics\":" << scanStats_->describeSplit() << "}";
  }
  scanStats_->finishSplit();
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
  // The TableScan adds a split only after `next` has finished the previous one;
  // this finishes one that was left open regardless.
  finishSplit();

  auto clpSplit = std::dynamic_pointer_cast<ClpConnectorSplit>(split);
  scanStats_->beginSplit();
  // The split's path as the coordinator sent it, not the signed URL.
  splitPath_ = clpSplit->path_;
  ScanPhaseTimer timer(scanStats_.get(), ScanPhase::kAddSplit);

  cacheAborts_ += static_cast<bool>(cacheBuilder_);
  cacheBuilder_.reset();
  pendingCacheKey_.clear();

  std::string splitPath = clpSplit->path_;
  clp_s::InputSource inputSource;
  clp_s::NetworkAuthOption networkAuthOption{.method = clp_s::AuthMethod::None};
  if (ClpConfig::StorageType::kFs == storageType_) {
    inputSource = clp_s::InputSource::Filesystem;
  } else if (ClpConfig::StorageType::kS3 == storageType_) {
    inputSource = clp_s::InputSource::Network;
    splitPath = s3AuthProvider_->constructS3Url(clpSplit->path_);
    networkAuthOption = s3AuthProvider_->networkAuthOption();
  } else {
    VELOX_UNREACHABLE();
  }

  const std::string query = clpSplit->kqlQuery_ && !clpSplit->kqlQuery_->empty()
      ? *clpSplit->kqlQuery_
      : "*";
  splitCache_ = nullptr;
  if (decodeCache_ && clpSplit->cacheable) {
    ScanPhaseTimer lookup(scanStats_.get(), ScanPhase::kCacheLookup);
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
        splitCache_ = "hit";
        return;
      }
      ++cacheMisses_;
      splitCache_ = "miss";
    }
  }

  if (ClpConnectorSplit::SplitType::kArchive == clpSplit->type_) {
    cursor_ = std::make_unique<search_lib::ClpArchiveCursor>(
        inputSource, splitPath, std::move(networkAuthOption), scanStats_);
  } else if (ClpConnectorSplit::SplitType::kIr == clpSplit->type_) {
    cursor_ = std::make_unique<search_lib::ClpIrCursor>(
        inputSource, splitPath, std::move(networkAuthOption), true);
  } else {
    VELOX_UNSUPPORTED(
        "Unsupported split type: {}", static_cast<int>(clpSplit->type_));
  }

  cursor_->executeQuery(query, fields_);
}

std::optional<RowVectorPtr> ClpDataSource::next(
    uint64_t size,
    ContinueFuture& future) {
  RowVectorPtr result;
  {
    ScanPhaseTimer timer(scanStats_.get(), ScanPhase::kNext);
    if (cachedSplit_) {
      ScanPhaseTimer replay(scanStats_.get(), ScanPhase::kCacheReplay);
      result = cachedSplit_->next(pool_, outputType_, size);
      if (result) {
        completedRows_ += result->size();
      }
    } else {
      // Capture starts lazily, when the split actually begins scanning, so
      // that admission reflects the splits in flight rather than every split
      // the operator created up front.
      if (!pendingCacheKey_.empty()) {
        ScanPhaseTimer capture(scanStats_.get(), ScanPhase::kCacheCapture);
        cacheBuilder_ =
            decodeCache_->startCapture(std::exchange(pendingCacheKey_, {}));
      }

      auto rowsScanned = cursor_->fetchNext(size);
      auto rowsFiltered = cursor_->getNumFilteredRows();
      if (rowsFiltered != 0) {
        completedRows_ += rowsScanned;
        result = std::dynamic_pointer_cast<RowVector>(
            cursor_->createVector(pool_, outputType_, rowsFiltered));
        if (cacheBuilder_) {
          {
            // The capture loads every column now; without it, the operators
            // above would load them lazily (see `clpCacheMaterialize…`).
            ScanPhaseTimer materialize(
                scanStats_.get(), ScanPhase::kCacheMaterialize);
            result->loadedVector();
          }
          ScanPhaseTimer capture(scanStats_.get(), ScanPhase::kCacheCapture);
          if (!cacheBuilder_->append(result)) {
            ++cacheAborts_;
            cacheBuilder_.reset();
          }
        }
      } else if (cacheBuilder_) {
        // Publish while the cursor still exists: only it knows whether the
        // whole split was read.
        ScanPhaseTimer capture(scanStats_.get(), ScanPhase::kCacheCapture);
        if (cursor_->finishedSplit()) {
          cacheInserts_ += cacheBuilder_->publish();
        } else {
          ++cacheAborts_;
        }
        cacheBuilder_.reset();
      }
    }
  }
  if (nullptr == result) {
    // The split is finished. Closing its archive now, rather than when the
    // next split arrives, lets the TableScan's end-of-split snapshot of
    // `getRuntimeStats` include the close, the last split's too.
    finishSplit();
  }
  return result;
}

} // namespace facebook::velox::connector::clp
