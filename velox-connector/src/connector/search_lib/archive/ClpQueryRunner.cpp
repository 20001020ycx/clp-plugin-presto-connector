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

#include "connector/search_lib/archive/ClpQueryRunner.h"

#include "clp_s/search/ast/FilterExpr.hpp"
#include "clp_s/search/ast/Literal.hpp"
#include "clp_s/search/ast/OrExpr.hpp"

using namespace clp_s;
using namespace clp_s::search;

namespace facebook::velox::connector::clp::search_lib {

namespace {

/// Appends to `lookupExpr` one copy of each string filter in `expr` per string
/// type that the filter's column matches, with the copy's column matching only
/// that type.
void appendStringFiltersByType(
    const std::shared_ptr<ast::Expression>& expr,
    ast::Expression* lookupExpr) {
  if (expr->has_only_expression_operands()) {
    for (const auto& operand : expr->get_op_list()) {
      appendStringFiltersByType(
          std::static_pointer_cast<ast::Expression>(operand), lookupExpr);
    }
    return;
  }

  auto filter = std::dynamic_pointer_cast<ast::FilterExpr>(expr);
  if (nullptr == filter) {
    return;
  }
  for (const auto stringType :
       {ast::LiteralType::ClpStringT, ast::LiteralType::VarStringT}) {
    if (!filter->get_column()->matches_type(stringType)) {
      continue;
    }
    filter->copy_append(lookupExpr);
    std::static_pointer_cast<ast::FilterExpr>(lookupExpr->get_op_list().back())
        ->get_column()
        ->set_matching_type(stringType);
  }
}

/// Builds the expression that `QueryRunner::global_init()` precomputes string
/// dictionary lookups from: an OR of the string filters in `expr`, each split
/// into one filter per string type.
///
/// `QueryRunner::global_init()` skips a filter's VarString lookup when the
/// ClpString lookup for the same string is already cached. Schema matching
/// narrows each AND branch's columns to the types stored in that branch's
/// schemas, so the same literal can appear in a ClpString-only filter before a
/// filter that also matches VarString. That VarString lookup is then never
/// computed, and filtering a schema that stores the column as a VarString
/// throws `std::out_of_range` ("map::at"). With one string type per filter,
/// each lookup is computed once, regardless of the order of the filters.
std::shared_ptr<ast::Expression> makeStringLookupExpr(
    const std::shared_ptr<ast::Expression>& expr) {
  auto lookupExpr = ast::OrExpr::create();
  appendStringFiltersByType(expr, lookupExpr.get());
  return lookupExpr;
}

} // namespace

ClpQueryRunner::ClpQueryRunner(
    const std::shared_ptr<SchemaMatch>& match,
    const std::shared_ptr<ast::Expression>& expr,
    const std::shared_ptr<ArchiveReader>& archiveReader,
    bool ignoreCase,
    const std::shared_ptr<Projection>& projection)
    : QueryRunner(match, makeStringLookupExpr(expr), archiveReader, ignoreCase),
      projection_(projection) {}

void ClpQueryRunner::init(
    clp_s::SchemaReader* schemaReader,
    std::unordered_map<int32_t, clp_s::BaseColumnReader*> const& columnMap) {
  numMessages_ = schemaReader->get_num_messages();
  curMessage_ = 0;
  clear_readers();

  projectedColumns_.clear();
  auto matchingNodesList = projection_->get_ordered_matching_nodes();
  for (const auto& nodeIds : matchingNodesList) {
    if (nodeIds.empty()) {
      projectedColumns_.push_back(nullptr);
      continue;
    }

    // Try to find a matching column in columnMap
    bool foundReader = false;
    for (const auto nodeId : nodeIds) {
      auto columnIt = columnMap.find(nodeId);
      if (columnIt != columnMap.end()) {
        projectedColumns_.push_back(columnIt->second);
        foundReader = true;
        break;
      }
    }

    if (!foundReader) {
      projectedColumns_.push_back(nullptr);
    }
  }

  for (const auto& [columnId, columnReader] : columnMap) {
    initialize_reader(columnId, columnReader);
  }
}

uint64_t ClpQueryRunner::fetchNext(
    uint64_t numRows,
    const std::shared_ptr<std::vector<uint64_t>>& filteredRowIndices) {
  size_t rowsfiltered{0};
  size_t rowsScanned{0};
  while (curMessage_ < numMessages_) {
    if (filter(curMessage_)) {
      filteredRowIndices->emplace_back(curMessage_);
      rowsfiltered += 1;
    }

    curMessage_ += 1;
    rowsScanned += 1;
    if (rowsfiltered >= numRows) {
      break;
    }
  }
  return rowsScanned;
}

} // namespace facebook::velox::connector::clp::search_lib
