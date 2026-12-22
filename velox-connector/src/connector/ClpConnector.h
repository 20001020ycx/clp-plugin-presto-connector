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

#include "velox/connectors/Connector.h"

#include "connector/ClpConfig.h"

namespace facebook::velox::connector::clp {
class ClpConnector : public Connector {
public:
    ClpConnector(std::string const& id, std::shared_ptr<config::ConfigBase const> config);

    [[nodiscard]] std::shared_ptr<config::ConfigBase const> const& connectorConfig() const {
        return config_->config();
    }

    [[nodiscard]] bool canAddDynamicFilter() const override { return false; }

    std::unique_ptr<DataSource> createDataSource(
            RowTypePtr const& outputType,
            ConnectorTableHandlePtr const& tableHandle,
            connector::ColumnHandleMap const& columnHandles,
            ConnectorQueryCtx* connectorQueryCtx
    ) override;

    bool supportsSplitPreload() const override { return false; }

    std::unique_ptr<DataSink> createDataSink(
            RowTypePtr inputType,
            ConnectorInsertTableHandlePtr connectorInsertTableHandle,
            ConnectorQueryCtx* connectorQueryCtx,
            CommitStrategy commitStrategy
    ) override;

private:
    std::shared_ptr<ClpConfig const> config_;
};

class ClpConnectorFactory : public ConnectorFactory {
public:
    static constexpr char const* kClpConnectorName = "clp";

    ClpConnectorFactory();
    explicit ClpConnectorFactory(char const* connectorName);

    std::shared_ptr<Connector> newConnector(
            std::string const& id,
            std::shared_ptr<config::ConfigBase const> config,
            folly::Executor* /*ioExecutor*/,
            folly::Executor* /*cpuExecutor*/
    ) override {
        return std::make_shared<ClpConnector>(id, config);
    }
};
}  // namespace facebook::velox::connector::clp
