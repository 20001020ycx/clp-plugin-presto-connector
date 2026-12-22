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
class ClpColumnHandle : public ColumnHandle {
public:
    ClpColumnHandle(
            std::string const& columnName,
            std::string const& originalColumnName,
            TypePtr const& columnType
    )
            : columnName_(columnName),
              originalColumnName_(originalColumnName),
              columnType_(columnType) {}

    std::string const& name() const override { return columnName_; }

    std::string const& columnName() const { return columnName_; }

    std::string const& originalColumnName() const { return originalColumnName_; }

    TypePtr const& columnType() const { return columnType_; }

    static inline std::string const jsonStringColumnName_ = "__json_string";

private:
    std::string const columnName_;
    std::string const originalColumnName_;
    TypePtr const columnType_;
};
}  // namespace facebook::velox::connector::clp
