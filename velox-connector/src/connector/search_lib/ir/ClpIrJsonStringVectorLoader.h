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

#include "connector/search_lib/BaseClpCursor.h"

namespace facebook::velox::connector::clp::search_lib {
/// VectorLoader that performs on-demand JSON serialization of IR log events.
/// Converts KeyValuePairLogEvent instances into JSON string representations
/// when loading lazy vectors for __json_string columns.
class ClpIrJsonStringVectorLoader : public VectorLoader {
public:
    ClpIrJsonStringVectorLoader(
            std::shared_ptr<
                    std::vector<std::unique_ptr<::clp::ffi::KeyValuePairLogEvent>> const
            > const& filteredLogEvents
    )
            : filteredLogEvents_(filteredLogEvents) {}

private:
    void loadInternal(
            RowSet rows,
            ValueHook* hook,
            vector_size_t resultSize,
            VectorPtr* result
    ) override;

    std::shared_ptr<std::vector<std::unique_ptr<::clp::ffi::KeyValuePairLogEvent>> const>
            filteredLogEvents_;
};
}  // namespace facebook::velox::connector::clp::search_lib
