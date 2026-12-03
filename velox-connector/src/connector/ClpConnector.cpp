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

#include "velox/common/config/Config.h"
#include "connector/ClpConnector.h"
#include "connector/ClpDataSource.h"
#include "connector/ClpDecodeCache.h"

namespace facebook::velox::connector::clp {

ClpConnector::ClpConnector(
    const std::string& id,
    std::shared_ptr<const config::ConfigBase> config)
    : Connector(id), config_(std::make_shared<ClpConfig>(std::move(config))) {
  const auto& options = config_->decodeCache();
  if (options.enabled) {
    decodeCache_ = std::make_shared<ClpDecodeCache>(id, options);
  }
}

std::unique_ptr<DataSource> ClpConnector::createDataSource(
    const RowTypePtr& outputType,
    const ConnectorTableHandlePtr& tableHandle,
    const connector::ColumnHandleMap& columnHandles,
    ConnectorQueryCtx* connectorQueryCtx) {
  std::string scanLabel;
  if (config_->logSplitStats()) {
    scanLabel = connectorQueryCtx->taskId() + "/" +
        connectorQueryCtx->planNodeId() + "/" +
        std::to_string(connectorQueryCtx->driverId());
  }

  const auto* session = connectorQueryCtx->sessionProperties();
  const auto bytes =
      session->get<int64_t>(ClpConfig::kDecodeCacheBytesSession, 0);
  const bool clear =
      session->get<bool>(ClpConfig::kDecodeCacheClearSession, false);
  const bool log =
      session->get<bool>(ClpConfig::kDecodeCacheStatsSession, false);
  if (bytes != 0 || clear || log) {
    const auto& options = config_->decodeCache();
    VELOX_USER_CHECK(
        decodeCache_ && options.managementEnabled,
        "Decode cache management is disabled for this catalog");
    VELOX_USER_CHECK(
        bytes >= 0 && static_cast<uint64_t>(bytes) <= options.capacityBytes,
        "decode_cache_bytes must be between 0 and {}",
        options.capacityBytes);
    decodeCache_->manage(
        connectorQueryCtx->queryId(),
        connectorQueryCtx->memoryPool()->root()->shared_from_this(),
        bytes,
        clear,
        log);
  }
  return std::make_unique<ClpDataSource>(
      outputType,
      tableHandle,
      columnHandles,
      connectorQueryCtx->memoryPool(),
      config_,
      session->get<bool>(ClpConfig::kDecodeCacheEnabledSession, true)
          ? decodeCache_
          : nullptr,
      std::move(scanLabel));
}

std::unique_ptr<DataSink> ClpConnector::createDataSink(
    RowTypePtr inputType,
    ConnectorInsertTableHandlePtr connectorInsertTableHandle,
    ConnectorQueryCtx* connectorQueryCtx,
    CommitStrategy commitStrategy) {
  VELOX_NYI("createDataSink for ClpConnector is not implemented!");
}

ClpConnectorFactory::ClpConnectorFactory()
    : ConnectorFactory(kClpConnectorName) {}

ClpConnectorFactory::ClpConnectorFactory(const char* connectorName)
    : ConnectorFactory(connectorName) {}

} // namespace facebook::velox::connector::clp
