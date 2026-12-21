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
package com.facebook.presto.plugin.clp;

import static com.facebook.presto.common.type.BigintType.BIGINT;
import static com.facebook.presto.common.type.VarcharType.VARCHAR;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertThrows;
import static org.testng.Assert.assertTrue;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.List;
import java.util.Optional;
import java.util.Set;
import java.util.UUID;

import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider;
import com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider;

public class TestClpSharedMetadata {
    @Test
    public void testDatasetIsolation() throws SQLException {
        String url = "jdbc:h2:mem:" + UUID.randomUUID() + ";MODE=MySQL;DATABASE_TO_UPPER=FALSE";
        ClpConfig config = new ClpConfig().setMetadataDbUrl(url).setMetadataTablePrefix("test_");
        ClpMySqlMetadataProvider provider = new ClpMySqlMetadataProvider(config);
        try (
                Connection connection = DriverManager.getConnection(url);
                Statement statement = connection.createStatement()
        ) {
            statement.execute(
                    "CREATE TABLE test_datasets (id SMALLINT PRIMARY KEY, name VARCHAR(255),"
                            + " archive_storage_path VARCHAR(4096), is_deleted BOOLEAN)"
            );
            statement.execute(
                    "CREATE TABLE test_column_metadata (dataset_id SMALLINT,"
                            + " name VARBINARY(2048), type TINYINT)"
            );
            assertTrue(provider.listTableHandles("default").isEmpty());
            statement.execute(
                    "INSERT INTO test_datasets VALUES (1, 'http_logs', '/archives/http_logs', FALSE),"
                            + " (2, 'hdfs', 'prefix/hdfs', FALSE), (3, 'retired', '/old', TRUE)"
            );
            statement.execute(
                    "INSERT INTO test_column_metadata VALUES (1, STRINGTOUTF8('status'), 0),"
                            + " (2, STRINGTOUTF8('status'), 3), (2, STRINGTOUTF8('café'), 2),"
                            + " (3, STRINGTOUTF8('old'), 0)"
            );

            SchemaTableName http = new SchemaTableName("default", "http_logs");
            SchemaTableName hdfs = new SchemaTableName("default", "hdfs");
            ClpTableHandle table = new ClpTableHandle(http, "/archives/http_logs");
            assertEquals(
                    Set.copyOf(provider.listTableHandles("default")),
                    Set.of(table, new ClpTableHandle(hdfs, "prefix/hdfs"))
            );
            assertEquals(
                    provider.listColumnHandles(http),
                    List.of(new ClpColumnHandle("status", BIGINT))
            );
            assertEquals(
                    Set.copyOf(provider.listColumnHandles(hdfs)),
                    Set.of(
                            new ClpColumnHandle("status", VARCHAR),
                            new ClpColumnHandle("café", VARCHAR)
                    )
            );
            assertTrue(
                    provider.listColumnHandles(new SchemaTableName("default", "retired")).isEmpty()
            );

            ClpTableLayoutHandle layout = new ClpTableLayoutHandle(table, Optional.empty());
            assertThrows(
                    PrestoException.class,
                    () -> new ClpMySqlSplitProvider(config).listSplits(layout)
            );
        }
    }

    @Test
    public void testUnrecognizedLayout() throws SQLException {
        String url = "jdbc:h2:mem:" + UUID.randomUUID() + ";MODE=MySQL;DATABASE_TO_UPPER=FALSE";
        ClpConfig config = new ClpConfig().setMetadataDbUrl(url).setMetadataTablePrefix("test_");
        try (
                Connection connection = DriverManager.getConnection(url);
                Statement statement = connection.createStatement()
        ) {
            statement.execute("CREATE TABLE test_datasets (name VARCHAR(255))");
            ClpMySqlMetadataProvider provider = new ClpMySqlMetadataProvider(config);
            assertThrows(PrestoException.class, () -> provider.listTableHandles("default"));
        }
    }
}
