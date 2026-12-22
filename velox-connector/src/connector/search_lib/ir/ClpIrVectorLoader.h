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

#include "ffi/ir_stream/Deserializer.hpp"
#include "velox/vector/FlatVector.h"
#include "velox/vector/LazyVector.h"
#include <simdjson.h>

#include "connector/search_lib/BaseClpCursor.h"

namespace facebook::velox::connector::clp::search_lib {
class ClpIrVectorLoader : public VectorLoader {
public:
    ClpIrVectorLoader(
            std::shared_ptr<
                    std::vector<std::unique_ptr<::clp::ffi::KeyValuePairLogEvent>> const
            > const& filteredLogEvents,
            bool isResolved,
            std::vector<::clp::ffi::SchemaTree::Node::id_t> nodeIds,
            std::string_view nodeName,
            ColumnType nodeType
    )
            : filteredLogEvents_(filteredLogEvents),
              isResolved_(isResolved),
              nodeIds_(std::move(nodeIds)),
              nodeName_(nodeName),
              nodeType_(nodeType) {}

private:
    simdjson::ondemand::parser arrayParser_;
    std::shared_ptr<std::vector<std::unique_ptr<::clp::ffi::KeyValuePairLogEvent>> const>
            filteredLogEvents_;
    bool isResolved_{};
    std::vector<::clp::ffi::SchemaTree::Node::id_t> nodeIds_;
    std::string nodeName_;
    ColumnType nodeType_;

    void loadInternal(
            RowSet rows,
            ValueHook* hook,
            vector_size_t resultSize,
            VectorPtr* result
    ) override;
};
}  // namespace facebook::velox::connector::clp::search_lib
