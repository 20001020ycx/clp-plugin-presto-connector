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

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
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

struct ScanColumn {
  std::shared_ptr<const ClpColumnHandle> handle;
  column_index_t output;
  std::string type;
};

auto cacheColumnIdentity(const ScanColumn& column) {
  return std::tie(column.handle->originalColumnName(), column.type);
}

// Presto can both reorder and rename scan variables. Use the CLP column
// descriptors for storage and keep each nested ROW in its declared order.
RowTypePtr cacheRowType(
    const RowTypePtr& output,
    std::vector<ScanColumn>& columns,
    std::vector<column_index_t>& outputChannels) {
  std::stable_sort(
      columns.begin(), columns.end(), [](const auto& a, const auto& b) {
        return cacheColumnIdentity(a) < cacheColumnIdentity(b);
      });
  std::vector<std::string> names;
  std::vector<TypePtr> types;
  bool remap = false;
  for (column_index_t i = 0; i < columns.size(); ++i) {
    const auto& column = columns[i];
    names.push_back(column.handle->originalColumnName());
    types.push_back(output->childAt(column.output));
    remap |= i != column.output || names.back() != output->nameOf(i);
  }
  if (!remap) {
    return output;
  }
  outputChannels.resize(columns.size());
  for (column_index_t i = 0; i < columns.size(); ++i) {
    outputChannels[columns[i].output] = i;
  }
  return ROW(std::move(names), std::move(types));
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
      scanType_(outputType),
      scanStats_(std::make_shared<search_lib::ClpScanStats>()),
      logSplitStats_(clpConfig->logSplitStats()),
      scanLabel_(std::move(scanLabel)),
      decodeCache_(std::move(decodeCache)) {
  auto clpTableHandle =
      std::dynamic_pointer_cast<const ClpTableHandle>(tableHandle);
  storageType_ = clpConfig->storageType();
  s3AuthProvider_ = clpConfig->s3AuthProvider();

  sourceColumns_.reserve(outputType->size());
  for (column_index_t i = 0; i < outputType->size(); ++i) {
    auto const& outputName = outputType->nameOf(i);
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
    sourceColumns_.push_back(std::move(clpColumnHandle));
    auto const& column = sourceColumns_.back();
    addFieldsRecursively(column->columnType(), column->originalColumnName(), fields_);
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
    const std::string& parentName,
    std::vector<search_lib::Field>& fields) {
  if (columnType->kind() == TypeKind::ROW) {
    const auto& rowType = columnType->asRow();
    for (uint32_t i = 0; i < rowType.size(); ++i) {
      const auto& childType = rowType.childAt(i);
      const auto childName = parentName + "." + rowType.nameOf(i);
      addFieldsRecursively(childType, childName, fields);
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
    fields.emplace_back(search_lib::Field{clpColumnType, parentName});
  }
}

void ClpDataSource::ensureCacheLayout() {
  if (cacheLayoutReady_) {
    return;
  }
  std::vector<ScanColumn> columns;
  columns.reserve(sourceColumns_.size());
  for (column_index_t i = 0; i < sourceColumns_.size(); ++i) {
    columns.push_back({sourceColumns_[i], i, outputType_->childAt(i)->toString()});
  }
  scanType_ = cacheRowType(outputType_, columns, outputChannels_);
  std::vector<std::string> columnSignatures;
  std::vector<std::string> fieldSignatures;
  for (auto const& column : columns) {
    auto const& clpColumnHandle = column.handle;
    auto const columnName = clpColumnHandle->originalColumnName();
    auto const columnType = clpColumnHandle->columnType();
    auto const start = cacheFields_.size();
    addFieldsRecursively(columnType, columnName, cacheFields_);
    // Keep the leaves of a nested ROW together in their declared order.
    std::string signature;
    for (size_t i = start; i < cacheFields_.size(); ++i) {
      auto const& field = cacheFields_[i];
      appendDecodeCacheKeyValue(
          signature, std::to_string(static_cast<int>(field.type)));
      appendDecodeCacheKeyValue(signature, field.name);
    }
    cacheProjection_ += signature;
    if (!outputChannels_.empty()) {
      columnSignatures.push_back(std::move(signature));
    }
    std::string fieldSignature;
    appendDecodeCacheKeyValue(fieldSignature, column.type);
    appendDecodeCacheKeyValue(fieldSignature, columnName);
    fieldSignatures.push_back(std::move(fieldSignature));
  }
  appendDecodeCacheKeyValue(cacheProjection_, scanType_->toString());
  if (!outputChannels_.empty()) {
    for (auto channel : outputChannels_) {
      legacyProjection_ += columnSignatures[channel];
    }
    appendDecodeCacheKeyValue(legacyProjection_, outputType_->toString());
  }
  if (columns.size() <= 32 && cacheProjection_.size() <= 4096) {
    auto coverage = std::make_shared<CacheCoverage>();
    coverage->type = scanType_;
    coverage->fields = std::move(fieldSignatures);
    scanCoverage_ = std::move(coverage);
  }
  cacheLayoutReady_ = true;
}

RowVectorPtr ClpDataSource::inOutputOrder(RowVectorPtr rows) const {
  if (!rows || outputChannels_.empty()) {
    return rows;
  }
  std::vector<VectorPtr> children;
  children.reserve(outputChannels_.size());
  for (auto channel : outputChannels_) {
    children.push_back(rows->childAt(channel));
  }
  return std::make_shared<RowVector>(
      pool_, outputType_, rows->nulls(), rows->size(), std::move(children));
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
  legacyHit_ = false;
  useCacheLayout_ = false;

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
      useCacheLayout_ = true;
      ensureCacheLayout();
      DecodeCacheKeyInput input{
          .catalog = clpSplit->connectorId,
          .splitKind = std::to_string(static_cast<int>(clpSplit->type_)),
          .path = splitPath,
          .fileIdentity = std::move(identity),
          .query = query,
          .projection = cacheProjection_};
      pendingCacheKey_ = buildDecodeCacheKey(input);
      std::string legacyKey;
      if (!legacyProjection_.empty()) {
        auto legacyInput = input;
        legacyInput.projection = legacyProjection_;
        legacyKey = buildDecodeCacheKey(legacyInput);
      }
      archiveCacheInput_ = std::move(input);
      cachedSplit_ = decodeCache_->find(
          pendingCacheKey_,
          &*archiveCacheInput_,
          scanCoverage_ ? scanCoverage_.get() : nullptr,
          legacyKey,
          legacyHit_);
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

  cursor_->executeQuery(query, useCacheLayout_ ? cacheFields_ : fields_);
}

std::optional<RowVectorPtr> ClpDataSource::next(
    uint64_t size,
    ContinueFuture& future) {
  RowVectorPtr result;
  {
    ScanPhaseTimer timer(scanStats_.get(), ScanPhase::kNext);
    if (cachedSplit_) {
      auto rows = cachedSplit_->next(
          pool_, legacyHit_ ? outputType_ : scanType_, size);
      if (rows) {
        completedRows_ += rows->size();
        result = legacyHit_ ? rows : inOutputOrder(std::move(rows));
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
                    !cacheBuilder_->empty()
                        ? archive.cacheReplayColumns(
                              scanType_, range ? &*range : nullptr)
                        : std::vector<CacheReplayColumn>{},
                    scanCoverage_.get());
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
            cursor_->createVector(
                pool_,
                useCacheLayout_ ? scanType_ : outputType_,
                rowsFiltered));
        if (cacheBuilder_ && !cacheBuilder_->append(rows)) {
          ++cacheAborts_;
          cacheBuilder_.reset();
        }
        result = useCacheLayout_ ? inOutputOrder(std::move(rows)) : std::move(rows);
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
