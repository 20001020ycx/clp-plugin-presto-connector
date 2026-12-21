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

import static com.facebook.presto.plugin.clp.ClpMetadata.DEFAULT_SCHEMA_NAME;
import static com.facebook.presto.plugin.clp.ClpSplit.SplitType.ARCHIVE;
import static java.util.UUID.randomUUID;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertThrows;
import static org.testng.Assert.assertTrue;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.List;
import java.util.Optional;

import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider;

public class TestClpSharedArchiveSplits {
    @Test
    public void testListSharedArchives() throws SQLException {
        String url = "jdbc:h2:mem:" + randomUUID() + ";MODE=MySQL;DATABASE_TO_UPPER=FALSE";
        ClpConfig config = new ClpConfig().setMetadataDbUrl(url).setMetadataTablePrefix("test_");
        ClpMySqlSplitProvider provider = new ClpMySqlSplitProvider(config);
        try (
                Connection connection = DriverManager.getConnection(url);
                Statement statement = connection.createStatement()
        ) {
            statement.execute(
                    "CREATE TABLE test_datasets (id SMALLINT PRIMARY KEY, name VARCHAR,"
                            + " archive_storage_path VARCHAR, is_deleted BOOLEAN, retention_period_minutes INT)"
            );
            statement.execute(
                    "INSERT INTO test_datasets VALUES"
                            + " (1, 'logs', '/archives/logs', FALSE, NULL),"
                            + " (2, 'hdfs', 'prefix/hdfs', FALSE, NULL),"
                            + " (3, 'empty', '/archives/empty', FALSE, NULL)"
            );
            statement.execute(
                    "CREATE TABLE test_archives (id BIGINT, dataset_id SMALLINT,"
                            + " uuid BINARY(16) NOT NULL)"
            );
            statement.execute(
                    "INSERT INTO test_archives VALUES"
                            + " (101, 1, X'550E8400E29B41D4A716446655440000'),"
                            + " (102, 2, X'FFEEDDCCBBAA99887766554433221100')"
            );

            ClpTableLayoutHandle logs = layout("logs", "/archives/logs");
            List<ClpSplit> splits = provider.listSplits(logs);
            assertEquals(splits.size(), 1);
            assertEquals(
                    splits.get(0).getPath(),
                    "/archives/logs/550e8400-e29b-41d4-a716-446655440000"
            );
            assertEquals(splits.get(0).getType(), ARCHIVE);
            assertEquals(splits.get(0).getKqlQuery(), logs.getKqlQuery());

            List<ClpSplit> hdfs = provider.listSplits(layout("hdfs", "prefix/hdfs"));
            assertEquals(hdfs.size(), 1);
            assertEquals(hdfs.get(0).getPath(), "prefix/hdfs/ffeeddcc-bbaa-9988-7766-554433221100");
            assertTrue(provider.listSplits(layout("empty", "/archives/empty")).isEmpty());

            // A cached table handle can outlive the dataset.
            statement.execute("UPDATE test_datasets SET is_deleted = TRUE WHERE id = 1");
            assertTrue(provider.listSplits(logs).isEmpty());

            statement.execute("DROP TABLE test_archives");
            assertThrows(PrestoException.class, () -> provider.listSplits(logs));
        }
    }

    private static ClpTableLayoutHandle layout(String dataset, String path) {
        return new ClpTableLayoutHandle(
                new ClpTableHandle(new SchemaTableName(DEFAULT_SCHEMA_NAME, dataset), path),
                Optional.of("level:ERROR")
        );
    }
}
