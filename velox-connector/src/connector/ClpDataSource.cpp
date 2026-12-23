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
  cancel();
  // A split that the scan abandoned, for example once the query had enough
  // rows. The TableScan took its last snapshot of the metrics before this, so
  // this close reaches only the per-split log.
  finishSplit();
}

void ClpDataSource::cancel() {
  if (cacheBuilder_) {
    ++cacheAborts_;
    cacheBuilder_.reset();
  }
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
    // TableScan snapshots runtime stats before calling cancel() on close, so
    // an active capture at that point is about to be aborted.
    const uint64_t aborted = cacheAborts_ + static_cast<bool>(cacheBuilder_);
    result.emplace("clp.decodeCache.hits", RuntimeMetric(cacheHits_));
    result.emplace("clp.decodeCache.coveringHits", RuntimeMetric(coveringHits_));
    result.emplace("clp.decodeCache.refinedHits", RuntimeMetric(refinedHits_));
    result.emplace(
        "clp.decodeCache.emptyCoveringHits", RuntimeMetric(emptyCoveringHits_));
    result.emplace("clp.decodeCache.misses", RuntimeMetric(cacheMisses_));
    result.emplace("clp.decodeCache.inserts", RuntimeMetric(cacheInserts_));
    result.emplace("clp.decodeCache.abortedCaptures", RuntimeMetric(aborted));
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
              << "\",\"path\":\"" << escapeJson(splitPath_)
              << "\",\"metrics\":" << scanStats_->describeSplit() << "}";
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
  cursor_.reset();
  cachedSplit_.reset();
  pendingCacheKey_.clear();
  archiveCacheInput_.reset();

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
  if (decodeCache_ && clpSplit->cacheable &&
      ClpConnectorSplit::SplitType::kArchive == clpSplit->type_) {
    const bool local = storageType_ == ClpConfig::StorageType::kFs;
    auto identity = local ? decodeCacheFileIdentity(splitPath) : std::string{};
    if (!local || !identity.empty()) {
      DecodeCacheKeyInput input{
          .catalog = clpSplit->connectorId,
          .splitKind = std::to_string(static_cast<int>(clpSplit->type_)),
          .path = splitPath,
          .fileIdentity = std::move(identity),
          .query = query,
          .projection = cacheProjection()};
      pendingCacheKey_ = buildDecodeCacheKey(input);
      archiveCacheInput_ = std::move(input);
      cachedSplit_ = decodeCache_->find(
          pendingCacheKey_,
          &*archiveCacheInput_);
      if (cachedSplit_) {
        pendingCacheKey_.clear();
        ++cacheHits_;
        coveringHits_ += cachedSplit_->covering();
        refinedHits_ += cachedSplit_->refined();
        emptyCoveringHits_ += cachedSplit_->covering() && cachedSplit_->empty();
        return;
      }
      ++cacheMisses_;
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
      auto rows = cachedSplit_->next(pool_, outputType_, size);
      if (rows) {
        completedRows_ += rows->size();
        result = rows;
      }
    } else {
      // Capture starts lazily, when the split actually begins scanning, so
      // that admission reflects the splits in flight rather than every split
      // the operator created up front.
      if (!pendingCacheKey_.empty()) {
        cacheBuilder_ =
            decodeCache_->startCapture(std::exchange(pendingCacheKey_, {}));
      }

      auto rowsScanned = cursor_->fetchNext(size);
      auto rowsFiltered = cursor_->getNumFilteredRows();
      if (rowsFiltered == 0) {
        if (cacheBuilder_) {
          if (cursor_->finishedSplit()) {
            if (cacheBuilder_->publish()) {
              ++cacheInserts_;
              if (archiveCacheInput_) {
                auto const& archive =
                    static_cast<search_lib::ClpArchiveCursor const&>(*cursor_);
                auto const range =
                    archiveCacheInput_->query.find("timestamp(") ==
                            std::string::npos
                    ? std::nullopt
                    : archive.cacheTimeRange();
                decodeCache_->rememberArchive(
                    *archiveCacheInput_,
                    cacheBuilder_->empty(),
                    range,
                    range && !cacheBuilder_->empty()
                        ? archive.cacheReplayColumns(outputType_, *range)
                        : std::vector<CacheReplayColumn>{});
              }
            }
          } else {
            ++cacheAborts_;
          }
          cacheBuilder_.reset();
        }
      } else {
        completedRows_ += rowsScanned;
        auto rows = std::dynamic_pointer_cast<RowVector>(
            cursor_->createVector(pool_, outputType_, rowsFiltered));
        if (cacheBuilder_ && !cacheBuilder_->append(rows)) {
          ++cacheAborts_;
          cacheBuilder_.reset();
        }
        result = rows;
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
