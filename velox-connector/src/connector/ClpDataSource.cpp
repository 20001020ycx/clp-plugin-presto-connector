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

#include "connector/ClpDataSource.h"

#include <optional>

#include "velox/vector/FlatVector.h"

#include "connector/ClpColumnHandle.h"
#include "connector/ClpConnectorSplit.h"
#include "connector/ClpTableHandle.h"
#include "connector/search_lib/archive/ClpArchiveCursor.h"
#include "connector/search_lib/ClpS3AuthProviderBase.h"
#include "connector/search_lib/ir/ClpIrCursor.h"

namespace facebook::velox::connector::clp {
ClpDataSource::ClpDataSource(
        RowTypePtr const& outputType,
        ConnectorTableHandlePtr const& tableHandle,
        connector::ColumnHandleMap const& columnHandles,
        velox::memory::MemoryPool* pool,
        std::shared_ptr<ClpConfig const>& clpConfig
)
        : pool_(pool),
          outputType_(outputType) {
    auto clpTableHandle = std::dynamic_pointer_cast<ClpTableHandle const>(tableHandle);
    storageType_ = clpConfig->storageType();
    s3AuthProvider_ = clpConfig->s3AuthProvider();

    for (auto const& outputName : outputType->names()) {
        auto columnHandle = columnHandles.find(outputName);
        VELOX_CHECK(
                columnHandle != columnHandles.end(),
                "ColumnHandle not found for output name: {}",
                outputName
        );
        auto clpColumnHandle
                = std::dynamic_pointer_cast<ClpColumnHandle const>(columnHandle->second);
        VELOX_CHECK_NOT_NULL(
                clpColumnHandle,
                "ColumnHandle must be an instance of ClpColumnHandle for output name: {}",
                outputName
        );
        auto columnName = clpColumnHandle->originalColumnName();
        auto columnType = clpColumnHandle->columnType();
        addFieldsRecursively(columnType, columnName);
    }
}

void ClpDataSource::addFieldsRecursively(TypePtr const& columnType, std::string const& parentName) {
    if (columnType->kind() == TypeKind::ROW) {
        auto const& rowType = columnType->asRow();
        for (uint32_t i = 0; i < rowType.size(); ++i) {
            auto const& childType = rowType.childAt(i);
            auto const childName = parentName + "." + rowType.nameOf(i);
            addFieldsRecursively(childType, childName);
        }
    } else {
        search_lib::ColumnType clpColumnType = search_lib::ColumnType::Unknown;
        switch (columnType->kind()) {
            case TypeKind::BOOLEAN:
                clpColumnType = search_lib::ColumnType::Boolean;
                break;
            case TypeKind::INTEGER:
            case TypeKind::BIGINT:
            case TypeKind::SMALLINT:
            case TypeKind::TINYINT:
                clpColumnType = search_lib::ColumnType::Integer;
                break;
            case TypeKind::DOUBLE:
            case TypeKind::REAL:
                clpColumnType = search_lib::ColumnType::Float;
                break;
            case TypeKind::VARCHAR:
                clpColumnType = search_lib::ColumnType::String;
                break;
            case TypeKind::ARRAY:
                clpColumnType = search_lib::ColumnType::Array;
                break;
            case TypeKind::TIMESTAMP:
                clpColumnType = search_lib::ColumnType::Timestamp;
                break;
            default:
                VELOX_USER_FAIL("Type not supported: {}", columnType->name());
        }
        fields_.emplace_back(search_lib::Field{clpColumnType, parentName});
    }
}

void ClpDataSource::addSplit(std::shared_ptr<ConnectorSplit> split) {
    auto clpSplit = std::dynamic_pointer_cast<ClpConnectorSplit>(split);

    std::string splitPath = clpSplit->path_;
    clp_s::InputSource inputSource;
    if (ClpConfig::StorageType::kFs == storageType_) {
        inputSource = clp_s::InputSource::Filesystem;
    } else if (ClpConfig::StorageType::kS3 == storageType_) {
        inputSource = clp_s::InputSource::Network;
        splitPath = s3AuthProvider_->constructS3Url(clpSplit->path_);
    } else {
        VELOX_UNREACHABLE();
    }

    if (ClpConnectorSplit::SplitType::kArchive == clpSplit->type_) {
        cursor_ = std::make_unique<search_lib::ClpArchiveCursor>(inputSource, splitPath);
    } else if (ClpConnectorSplit::SplitType::kIr == clpSplit->type_) {
        cursor_ = std::make_unique<search_lib::ClpIrCursor>(inputSource, splitPath, true);
    } else {
        VELOX_UNSUPPORTED("Unsupported split type: {}", static_cast<int>(clpSplit->type_));
    }

    auto pushDownQuery = clpSplit->kqlQuery_;
    if (pushDownQuery && !pushDownQuery->empty()) {
        cursor_->executeQuery(*pushDownQuery, fields_);
    } else {
        cursor_->executeQuery("*", fields_);
    }
}

std::optional<RowVectorPtr> ClpDataSource::next(uint64_t size, ContinueFuture& future) {
    auto rowsScanned = cursor_->fetchNext(size);
    auto rowsFiltered = cursor_->getNumFilteredRows();
    if (rowsFiltered == 0) {
        return nullptr;
    }
    completedRows_ += rowsScanned;
    return std::dynamic_pointer_cast<RowVector>(
            cursor_->createVector(pool_, outputType_, rowsFiltered)
    );
}
}  // namespace facebook::velox::connector::clp
