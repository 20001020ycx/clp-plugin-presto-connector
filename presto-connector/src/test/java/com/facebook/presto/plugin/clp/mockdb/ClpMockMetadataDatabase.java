/*
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
package com.facebook.presto.plugin.clp.mockdb;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.ByteBuffer;
import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.SQLException;
import java.util.UUID;

import com.facebook.presto.plugin.clp.ClpConfig;
import com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType;

/** In-memory H2 tables with the shared metadata columns read by the connector. */
public final class ClpMockMetadataDatabase implements AutoCloseable {
    private final String url = "jdbc:h2:mem:" + UUID.randomUUID()
            + ";MODE=MySQL;DATABASE_TO_UPPER=FALSE";
    private final Connection connection;

    public ClpMockMetadataDatabase() {
        try {
            connection = DriverManager.getConnection(url);
        } catch (SQLException e) {
            throw new AssertionError(e);
        }
        execute(
                "CREATE TABLE test_datasets (id SMALLINT AUTO_INCREMENT PRIMARY KEY, name VARCHAR(255) UNIQUE,"
                        + " archive_storage_path VARCHAR(4096) NOT NULL, is_deleted BOOLEAN NOT NULL DEFAULT FALSE)"
        );
        execute(
                "CREATE TABLE test_column_metadata (dataset_id SMALLINT, name VARBINARY(2048),"
                        + " type TINYINT, PRIMARY KEY (dataset_id, name, type))"
        );
        execute(
                "CREATE TABLE test_archives (id BIGINT AUTO_INCREMENT PRIMARY KEY, dataset_id SMALLINT,"
                        + " uuid BINARY(16) NOT NULL, begin_timestamp_millisecs BIGINT, end_timestamp_millisecs BIGINT)"
        );
    }

    public ClpConfig getConfig() {
        return new ClpConfig().setMetadataDbUrl(url).setMetadataTablePrefix("test_");
    }

    public void addDataset(String dataset, String path) {
        execute(
                "INSERT INTO test_datasets (name, archive_storage_path) VALUES (?, ?)",
                dataset,
                path
        );
    }

    public void addColumn(String dataset, String name, ClpSchemaTreeNodeType type) {
        execute(
                "INSERT INTO test_column_metadata (dataset_id, name, type)"
                        + " SELECT id, ?, ? FROM test_datasets WHERE name = ?",
                name.getBytes(UTF_8),
                type.getType(),
                dataset
        );
    }

    public void addArchive(String dataset, UUID uuid, long begin, long end) {
        byte[] bytes = ByteBuffer.allocate(16).putLong(uuid.getMostSignificantBits()).putLong(
                uuid.getLeastSignificantBits()
        ).array();
        execute(
                "INSERT INTO test_archives (dataset_id, uuid, begin_timestamp_millisecs, end_timestamp_millisecs)"
                        + " SELECT id, ?, ?, ? FROM test_datasets WHERE name = ?",
                bytes,
                begin,
                end,
                dataset
        );
    }

    public void execute(String sql, Object... parameters) {
        try (PreparedStatement statement = connection.prepareStatement(sql)) {
            for (int i = 0; i < parameters.length; ++i) {
                statement.setObject(i + 1, parameters[i]);
            }
            statement.executeUpdate();
        } catch (SQLException e) {
            throw new AssertionError(e);
        }
    }

    @Override
    public void close() {
        try {
            connection.close();
        } catch (SQLException e) {
            throw new AssertionError(e);
        }
    }
}
