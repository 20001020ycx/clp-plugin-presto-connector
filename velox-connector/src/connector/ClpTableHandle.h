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

namespace facebook::velox::connector::clp {
class ClpTableHandle : public ConnectorTableHandle {
public:
    ClpTableHandle(std::string const& connectorId, std::string const& tableName)
            : ConnectorTableHandle(connectorId),
              tableName_(tableName) {}

    std::string const& name() const override { return tableName_; }

    [[nodiscard]] std::string const& tableName() const { return tableName_; }

    std::string toString() const override;

    folly::dynamic serialize() const override;

private:
    std::string const tableName_;
};
}  // namespace facebook::velox::connector::clp
