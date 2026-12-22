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

#include "presto_cpp/external/json/nlohmann/json.hpp"
#include "presto_cpp/presto_protocol/core/ConnectorProtocol.h"
#include "presto_cpp/presto_protocol/core/presto_protocol_core.h"

#include "protocol/PrestoProtocolClp.h"

namespace facebook::presto::protocol::clp {
class ClpConnectorProtocol : public ConnectorProtocol {
public:
    // --- ConnectorTableHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorTableHandle> const& proto) const override {
        VELOX_NYI("to_json not implemented");
    }

    void from_json(json const& j, std::shared_ptr<ConnectorTableHandle>& proto) const override {
        VELOX_NYI("from_json not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorTableHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("Serialize not implemented");
    }

    void deserialize(
            std::string const& binaryData,
            std::shared_ptr<ConnectorTableHandle>& proto
    ) const override;

    // --- ConnectorTableLayoutHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorTableLayoutHandle> const& proto) const override {
        VELOX_NYI("to_json not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorTableLayoutHandle>& proto) const override {
        VELOX_NYI("from_json not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorTableLayoutHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("Serialize not implemented");
    }

    void deserialize(
            std::string const& binaryData,
            std::shared_ptr<ConnectorTableLayoutHandle>& proto
    ) const override;

    // --- ColumnHandle ---
    void to_json(json& j, std::shared_ptr<ColumnHandle> const& proto) const override {
        VELOX_NYI("to_json not implemented");
    }

    void from_json(json const& j, std::shared_ptr<ColumnHandle>& proto) const override {
        VELOX_NYI("from_json not implemented");
    }

    void serialize(std::shared_ptr<ColumnHandle> const& proto, std::string& thrift) const override {
        VELOX_NYI("Serialize not implemented");
    }

    void
    deserialize(std::string const& binaryData, std::shared_ptr<ColumnHandle>& proto) const override;

    // --- ConnectorInsertTableHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorInsertTableHandle> const& proto) const override {
        VELOX_NYI("ConnectorInsertTableHandle not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorInsertTableHandle>& proto) const override {
        VELOX_NYI("ConnectorInsertTableHandle not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorInsertTableHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("ConnectorInsertTableHandle not implemented");
    }

    void deserialize(
            std::string const& thrift,
            std::shared_ptr<ConnectorInsertTableHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorInsertTableHandle not implemented");
    }

    // --- ConnectorDistributedProcedureHandle ---
    void to_json(
            json& j,
            std::shared_ptr<ConnectorDistributedProcedureHandle> const& proto
    ) const override {
        VELOX_NYI("ConnectorDistributedProcedureHandle not implemented");
    }

    void from_json(
            json const& j,
            std::shared_ptr<ConnectorDistributedProcedureHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorDistributedProcedureHandle not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorDistributedProcedureHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("ConnectorDistributedProcedureHandle not implemented");
    }

    void deserialize(
            std::string const& thrift,
            std::shared_ptr<ConnectorDistributedProcedureHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorDistributedProcedureHandle not implemented");
    }

    // --- ConnectorOutputTableHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorOutputTableHandle> const& proto) const override {
        VELOX_NYI("ConnectorOutputTableHandle not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorOutputTableHandle>& proto) const override {
        VELOX_NYI("ConnectorOutputTableHandle not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorOutputTableHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("ConnectorOutputTableHandle not implemented");
    }

    void deserialize(
            std::string const& thrift,
            std::shared_ptr<ConnectorOutputTableHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorOutputTableHandle not implemented");
    }

    // --- ConnectorSplit ---
    void to_json(json& j, std::shared_ptr<ConnectorSplit> const& proto) const override {
        VELOX_NYI("to_json not implemented");
    }

    void from_json(json const& j, std::shared_ptr<ConnectorSplit>& proto) const override {
        VELOX_NYI("from_json not implemented");
    }

    void
    serialize(std::shared_ptr<ConnectorSplit> const& proto, std::string& thrift) const override {
        VELOX_NYI("Serialize not implemented");
    }

    void deserialize(
            std::string const& binaryData,
            std::shared_ptr<ConnectorSplit>& proto
    ) const override;

    // --- ConnectorPartitioningHandle ---
    void
    to_json(json& j, std::shared_ptr<ConnectorPartitioningHandle> const& proto) const override {
        VELOX_NYI("ConnectorPartitioningHandle not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorPartitioningHandle>& proto) const override {
        VELOX_NYI("ConnectorPartitioningHandle not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorPartitioningHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("ConnectorPartitioningHandle not implemented");
    }

    void deserialize(
            std::string const& thrift,
            std::shared_ptr<ConnectorPartitioningHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorPartitioningHandle not implemented");
    }

    // --- ConnectorTransactionHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorTransactionHandle> const& proto) const override {
        VELOX_NYI("to_json not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorTransactionHandle>& proto) const override {
        VELOX_NYI("from_json not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorTransactionHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("Serialize not implemented");
    }

    void deserialize(
            std::string const& binaryData,
            std::shared_ptr<ConnectorTransactionHandle>& proto
    ) const override;

    // --- ConnectorDeleteTableHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorDeleteTableHandle> const& proto) const override {
        VELOX_NYI("ConnectorDeleteTableHandle not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorDeleteTableHandle>& proto) const override {
        VELOX_NYI("ConnectorDeleteTableHandle not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorDeleteTableHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("ConnectorDeleteTableHandle not implemented");
    }

    void deserialize(
            std::string const& thrift,
            std::shared_ptr<ConnectorDeleteTableHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorDeleteTableHandle not implemented");
    }

    // --- ConnectorIndexHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorIndexHandle> const& proto) const override {
        VELOX_NYI("ConnectorIndexHandle not implemented");
    }

    void from_json(json const& j, std::shared_ptr<ConnectorIndexHandle>& proto) const override {
        VELOX_NYI("ConnectorIndexHandle not implemented");
    }

    void serialize(
            std::shared_ptr<ConnectorIndexHandle> const& proto,
            std::string& thrift
    ) const override {
        VELOX_NYI("ConnectorIndexHandle not implemented");
    }

    void deserialize(
            std::string const& thrift,
            std::shared_ptr<ConnectorIndexHandle>& proto
    ) const override {
        VELOX_NYI("ConnectorIndexHandle not implemented");
    }

    // --- ConnectorMergeTableHandle ---
    void to_json(json& j, std::shared_ptr<ConnectorMergeTableHandle> const& proto) const override {
        VELOX_NYI("ConnectorMergeTableHandle not implemented");
    }

    void
    from_json(json const& j, std::shared_ptr<ConnectorMergeTableHandle>& proto) const override {
        VELOX_NYI("ConnectorMergeTableHandle not implemented");
    }
};
}  // namespace facebook::presto::protocol::clp
