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

#include <utility>

#include "clp_s/search/Projection.hpp"
#include "clp_s/search/QueryRunner.hpp"

namespace clp_s {
class SchemaReader;
class SchemaTree;
class ArchiveReader;
class BaseColumnReader;
}  // namespace clp_s

namespace clp_s::search {
class SchemaMatch;
}  // namespace clp_s::search

namespace clp_s::search::ast {
class Expression;
}  // namespace clp_s::search::ast

namespace facebook::velox::connector::clp::search_lib {
/// Extends the generic QueryRunner to support column projection and row
/// filtering over CLP-S archives. It is used by the Velox-CLP connector to
/// efficiently identify matching rows and project relevant columns, which are
/// then consumed by the ClpVectorLoader.
class ClpQueryRunner : public clp_s::search::QueryRunner {
public:
    ClpQueryRunner(
            std::shared_ptr<clp_s::search::SchemaMatch> const& match,
            std::shared_ptr<clp_s::search::ast::Expression> const& expr,
            std::shared_ptr<clp_s::ArchiveReader> const& archiveReader,
            bool ignoreCase,
            clp_s::search::Projection projection
    )
            : clp_s::search::QueryRunner(match, expr, archiveReader, ignoreCase),
              projection_{std::move(projection)},
              projectedColumns_{projection_.get_num_projected_columns()} {}

    /// Initializes the filter with schema information and column readers.
    ///
    /// @param schemaReader A pointer to the SchemaReader.
    /// @param columnMap An unordered map associating column IDs with
    /// BaseColumnReader pointers.
    void init(
            clp_s::SchemaReader* schemaReader,
            std::unordered_map<int32_t, clp_s::BaseColumnReader*> const& columnMap
    ) override;

    /// Fetches the next set of rows from the cursor.
    ///
    /// @param numRows The maximum number of rows to fetch.
    /// @param filteredRowIndices A vector to store the row indices that match the
    /// filter.
    /// @return The number of rows scanned.
    uint64_t
    fetchNext(uint64_t numRows, std::shared_ptr<std::vector<uint64_t>> const& filteredRowIndices);

    /// @return A reference to the vector of BaseColumnReader pointers that
    /// represent the columns involved in the scanning operation.
    std::vector<clp_s::BaseColumnReader*> const& getProjectedColumns() { return projectedColumns_; }

private:
    std::shared_ptr<clp_s::search::ast::Expression> expr_;
    std::shared_ptr<clp_s::SchemaTree> schemaTree_;
    clp_s::search::Projection projection_;
    std::vector<clp_s::BaseColumnReader*> projectedColumns_;

    uint64_t curMessage_{};
    uint64_t numMessages_{};
};
}  // namespace facebook::velox::connector::clp::search_lib
