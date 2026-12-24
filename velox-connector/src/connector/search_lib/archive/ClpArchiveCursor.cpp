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

#include "connector/search_lib/archive/ClpArchiveCursor.h"

#include <filesystem>
#include <utility>

#include "clp_s/ArchiveReader.hpp"
#include "clp_s/search/ast/EmptyExpr.hpp"
#include "clp_s/search/ast/FilterExpr.hpp"
#include "clp_s/search/ast/SearchUtils.hpp"
#include "clp_s/search/ast/SetTimestampLiteralPrecision.hpp"
#include "clp_s/search/ast/TimestampLiteral.hpp"
#include "clp_s/search/EvaluateTimestampIndex.hpp"
#include "clp_s/search/Projection.hpp"
#include "clp_s/SingleFileArchiveDefs.hpp"
#include "clp_s/TraceableException.hpp"
#include <glog/logging.h>

#include "connector/ClpColumnHandle.h"
#include "connector/search_lib/archive/ClpArchiveJsonStringVectorLoader.h"
#include "connector/search_lib/archive/ClpArchiveVectorLoader.h"
#include "connector/search_lib/archive/ClpQueryRunner.h"

using namespace clp_s;
using namespace clp_s::search;
using namespace clp_s::search::ast;

namespace facebook::velox::connector::clp::search_lib {
namespace {
/// Before archive format v0.5.0, clp-s stored timestamps as DateString,
/// Integer, or Float. Since v0.5.0, it uses a dedicated Timestamp type.
/// We retain numeric matching only for backward compatibility with older
/// archives.
void restrictTimestampFilters(Expression& expr) {
    if (auto* const filter{dynamic_cast<FilterExpr*>(&expr)}) {
        if (std::dynamic_pointer_cast<TimestampLiteral>(filter->get_operand())) {
            filter->get_column()->set_matching_type(LiteralType::TimestampT);
        }
        return;
    }
    for (auto const& child : expr.get_op_list()) {
        restrictTimestampFilters(dynamic_cast<Expression&>(*child));
    }
}
}  // namespace

ClpArchiveCursor::ClpArchiveCursor(
        std::shared_ptr<s3::ReaderFactory const> s3ReaderFactory,
        std::string_view splitPath
)
        : BaseClpCursor(std::move(s3ReaderFactory), splitPath),
          filteredRowIndices_(std::make_shared<std::vector<uint64_t>>()) {}

ClpArchiveCursor::~ClpArchiveCursor() = default;

uint64_t ClpArchiveCursor::fetchNext(uint64_t numRows) {
    filteredRowIndices_->clear();
    projectedColumnIndex_ = 0;
    columnIndex_ = 0;

    if (ErrorCode::Success != errorCode_) {
        return 0;
    }

    if (false == currentSplitLoaded_) {
        errorCode_ = loadSplit();
        if (ErrorCode::Success != errorCode_) {
            return 0;
        }
    }

    while (currentSchemaIndex_ < matchedSchemas_.size()) {
        if (false == currentSchemaTableLoaded_) {
            currentSchemaId_ = matchedSchemas_[currentSchemaIndex_];
            if (EvaluatedValue::False == queryRunner_->schema_init(currentSchemaId_)) {
                currentSchemaIndex_ += 1;
                currentSchemaTableLoaded_ = false;
                errorCode_ = ErrorCode::DictionaryNotFound;
                continue;
            }

            schemaReader_ = &archiveReader_->read_schema_table(currentSchemaId_, false, false);
            schemaReader_->initialize_filter_with_column_map(*queryRunner_);

            errorCode_ = ErrorCode::Success;
            currentSchemaTableLoaded_ = true;
        }

        auto rowsScanned = queryRunner_->fetchNext(numRows, filteredRowIndices_);
        if (false == filteredRowIndices_->empty()) {
            return rowsScanned;
        }

        currentSchemaIndex_ += 1;
        currentSchemaTableLoaded_ = false;
    }

    return 0;
}

size_t ClpArchiveCursor::getNumFilteredRows() const {
    return filteredRowIndices_->size();
}

VectorPtr ClpArchiveCursor::createVector(
        memory::MemoryPool* pool,
        TypePtr const& vectorType,
        size_t vectorSize
) {
    auto const& projectedColumns{getProjectedColumns()};
    VELOX_CHECK_EQ(
            projectedColumns.size() + jsonStringColumnIndices_.size(),
            outputColumns_.size(),
            "Projected columns size {} does not match fields size {}",
            projectedColumns.size(),
            outputColumns_.size()
    );
    return createVectorHelper(pool, vectorType, vectorSize, projectedColumns);
}

std::vector<clp_s::BaseColumnReader*> const& ClpArchiveCursor::getProjectedColumns() const {
    if (queryRunner_) {
        return queryRunner_->getProjectedColumns();
    }
    static std::vector<clp_s::BaseColumnReader*> const kEmpty;
    return kEmpty;
}

ErrorCode ClpArchiveCursor::loadSplit() {
    if (s3ReaderFactory_) {
        auto const archiveId = std::filesystem::path{splitPath_}.filename().string();
        VELOX_CHECK(!archiveId.empty(), "Invalid S3 archive path.");
        auto reader = s3ReaderFactory_->open(splitPath_);
        try {
            archiveReader_ = std::make_shared<ArchiveReader>(
                    std::move(reader),
                    archiveId,
                    ArchiveReader::Options{}
            );
        } catch (clp_s::TraceableException const& e) {
            VLOG(2) << "Failed to open S3 archive. CLP error code: " << e.get_error_code();
            VELOX_FAIL("Failed to open S3 archive.");
        } catch (std::exception const&) {
            VELOX_FAIL("Failed to open S3 archive.");
        }
    } else {
        try {
            archiveReader_ = std::make_shared<ArchiveReader>(
                    get_path_object_for_raw_path(splitPath_),
                    ArchiveReader::Options{}
            );
        } catch (std::exception const& e) {
            VLOG(2) << "Failed to open archive file: " << e.what();
            return ErrorCode::InternalError;
        }
    }

    auto timestampDict = archiveReader_->get_timestamp_dictionary();
    auto schemaTree = archiveReader_->get_schema_tree();

    auto const legacyTimestamps{archiveReader_->has_deprecated_timestamp_format()};
    if (false == legacyTimestamps) {
        restrictTimestampFilters(*expr_);
    }
    auto const defaultTimestampPrecision{
            legacyTimestamps ? TimestampLiteral::Precision::Milliseconds
                             : TimestampLiteral::Precision::Nanoseconds
    };
    SetTimestampLiteralPrecision timestampPrecisionPass{defaultTimestampPrecision};
    expr_ = timestampPrecisionPass.run(expr_);

    EvaluateTimestampIndex timestampIndex(timestampDict);
    if (clp_s::EvaluatedValue::False == timestampIndex.run(expr_)) {
        VLOG(2) << "No matching timestamp ranges for query '" << query_ << "'";
        return ErrorCode::InvalidTimestampRange;
    }

    schemaMatch_ = std::make_shared<SchemaMatch>(archiveReader_, /*case_sensitive=*/true);
    if (expr_ = schemaMatch_->run(expr_); std::dynamic_pointer_cast<EmptyExpr>(expr_)) {
        VLOG(2) << "No matching schemas for query '" << query_ << "'";
        return ErrorCode::SchemaNotFound;
    }

    // Each requested column needs its own slot, even for repeated descriptors.
    Projection projection{Projection::Mode::Explicit, /*allow_duplicate_columns=*/true};
    try {
        for (size_t i = 0; i < outputColumns_.size(); i++) {
            auto const& column = outputColumns_[i];
            if (ClpColumnHandle::jsonStringColumnName_ == column.name) {
                jsonStringColumnIndices_.insert(i);
                continue;
            }
            std::vector<std::string> descriptorTokens;
            std::string descriptorNamespace;
            if (false
                == tokenize_column_descriptor(column.name, descriptorTokens, descriptorNamespace))
            {
                VLOG(2) << "Can not tokenize invalid column: '" << column.name << "'";
                return ErrorCode::InternalError;
            }

            auto columnDescriptor = ColumnDescriptor::create_from_escaped_tokens(
                    descriptorTokens,
                    descriptorNamespace
            );
            switch (column.type) {
                case ColumnType::String:
                    columnDescriptor->set_matching_types(LiteralType::StringT);
                    break;
                case ColumnType::Integer:
                    columnDescriptor->set_matching_types(LiteralType::IntegerT);
                    break;
                case ColumnType::Float:
                    columnDescriptor->set_matching_types(LiteralType::FloatT);
                    break;
                case ColumnType::Boolean:
                    columnDescriptor->set_matching_types(LiteralType::BooleanT);
                    break;
                case ColumnType::Array:
                    columnDescriptor->set_matching_types(LiteralType::ArrayT);
                    break;
                case ColumnType::Timestamp:
                    // Before v0.5.0, timestamp keys could be stored as ordinary numbers.
                    columnDescriptor->set_matching_types(
                            legacyTimestamps ? LiteralType::TimestampT | cIntegralTypes
                                             : LiteralType::TimestampT
                    );
                    break;
                default:
                    break;
            }

            projection.add_column(std::move(columnDescriptor));
        }
        projection.resolve_columns(*schemaTree);
    } catch (TraceableException& e) {
        VLOG(2) << e.what();
        return ErrorCode::InternalError;
    }

    if (auto const result = archiveReader_->read_metadata(); result.has_error()) {
        VLOG(2) << "Failed to read archive metadata: " << result.error().message();
        if (s3ReaderFactory_) {
            VELOX_FAIL("Failed to read S3 archive metadata.");
        }
        return ErrorCode::InternalError;
    }

    matchedSchemas_.clear();
    for (auto schemaId : archiveReader_->get_schema_ids()) {
        if (schemaMatch_->schema_matched(schemaId)) {
            matchedSchemas_.push_back(schemaId);
        }
    }

    if (matchedSchemas_.empty()) {
        return ErrorCode::SchemaNotFound;
    }

    EvaluateTimestampIndex timestamp_index(timestampDict);
    if (EvaluatedValue::False == timestamp_index.run(expr_)) {
        VLOG(2) << "No matching timestamp ranges for query '" << query_ << "'";
        return ErrorCode::InvalidTimestampRange;
    }

    currentSchemaIndex_ = 0;
    currentSchemaTableLoaded_ = false;

    archiveReader_->open_packed_streams();
    currentSplitLoaded_ = true;
    queryRunner_ = std::make_shared<ClpQueryRunner>(
            schemaMatch_,
            expr_,
            archiveReader_,
            false,
            std::move(projection)
    );
    queryRunner_->global_init();
    return ErrorCode::Success;
}

VectorPtr ClpArchiveCursor::createVectorHelper(
        memory::MemoryPool* pool,
        TypePtr const& vectorType,
        size_t vectorSize,
        std::vector<clp_s::BaseColumnReader*> const& projectedColumns
) {
    if (vectorType->kind() == TypeKind::ROW) {
        auto& rowType = vectorType->as<TypeKind::ROW>();
        uint32_t const numChildren = rowType.size();
        std::vector<VectorPtr> children;
        children.reserve(numChildren);

        for (uint32_t i = 0; i < numChildren; ++i) {
            children.push_back(
                    createVectorHelper(pool, rowType.childAt(i), vectorSize, projectedColumns)
            );
        }
        return std::make_shared<RowVector>(
                pool,
                vectorType,
                nullptr,
                vectorSize,
                std::move(children)
        );
    }
    auto vector = BaseVector::create(vectorType, vectorSize, pool);
    vector->setNulls(allocateNulls(vectorSize, pool, bits::kNull));

    if (jsonStringColumnIndices_.contains(columnIndex_)) {
        ++columnIndex_;
        return std::make_shared<LazyVector>(
                pool,
                vectorType,
                vectorSize,
                std::make_unique<ClpArchiveJsonStringVectorLoader>(
                        schemaReader_,
                        filteredRowIndices_
                ),
                std::move(vector)
        );
    }

    VELOX_CHECK_LT(
            projectedColumnIndex_,
            projectedColumns.size(),
            "Projected column index out of bounds"
    );
    auto* projectedColumn = projectedColumns[projectedColumnIndex_];
    auto projectedType = outputColumns_[columnIndex_].type;
    projectedColumnIndex_++;
    columnIndex_++;
    return std::make_shared<LazyVector>(
            pool,
            vectorType,
            vectorSize,
            std::make_unique<ClpArchiveVectorLoader>(
                    projectedColumn,
                    projectedType,
                    filteredRowIndices_
            ),
            std::move(vector)
    );
}
}  // namespace facebook::velox::connector::clp::search_lib
