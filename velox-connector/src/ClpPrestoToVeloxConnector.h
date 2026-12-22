/*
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

#include "presto_cpp/main/connectors/PrestoToVeloxConnector.h"
#include "presto_cpp/presto_protocol/core/ConnectorProtocol.h"

#include "protocol/ClpConnectorProtocol.h"

namespace facebook::presto {
class ClpPrestoToVeloxConnector final : public PrestoToVeloxConnector {
public:
    explicit ClpPrestoToVeloxConnector(std::string connectorName)
            : PrestoToVeloxConnector(std::move(connectorName)) {}

    std::unique_ptr<velox::connector::ConnectorSplit> toVeloxSplit(
            protocol::ConnectorId const& catalogId,
            protocol::ConnectorSplit const* connectorSplit,
            protocol::SplitContext const* splitContext
    ) const final;

    std::unique_ptr<velox::connector::ColumnHandle> toVeloxColumnHandle(
            protocol::ColumnHandle const* column,
            TypeParser const& typeParser
    ) const final;

    std::unique_ptr<velox::connector::ConnectorTableHandle> toVeloxTableHandle(
            protocol::TableHandle const& tableHandle,
            VeloxExprConverter const& exprConverter,
            TypeParser const& typeParser
    ) const final;

    std::unique_ptr<protocol::ConnectorProtocol> createConnectorProtocol() const final;
};
}  // namespace facebook::presto
