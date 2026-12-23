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
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertThrows;
import static org.testng.Assert.assertTrue;

import java.util.List;
import java.util.Optional;
import java.util.Set;

import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.mockdb.ClpMockMetadataDatabase;
import com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider;

public class TestClpSplit {
    @Test
    public void testListSplits() {
        try (ClpMockMetadataDatabase db = new ClpMockMetadataDatabase()) {
            db.addDataset("logs", "/archives/logs");
            db.addDataset("hdfs", "prefix/hdfs");
            db.execute(
                    "INSERT INTO test_archives (dataset_id, uuid) VALUES"
                            + " (1, X'550E8400E29B41D4A716446655440000'),"
                            + " (1, X'00000000000000000000000000000002'),"
                            + " (2, X'FFEEDDCCBBAA99887766554433221100')"
            );
            ClpMySqlSplitProvider provider = new ClpMySqlSplitProvider(db.getConfig());
            ClpTableLayoutHandle logs = layout("logs", "/archives/logs");
            List<ClpSplit> splits = provider.listSplits(logs);
            assertEquals(splits.size(), 2);
            assertEquals(
                    Set.of(splits.get(0).getPath(), splits.get(1).getPath()),
                    Set.of(
                            "/archives/logs/550e8400-e29b-41d4-a716-446655440000",
                            "/archives/logs/00000000-0000-0000-0000-000000000002"
                    )
            );
            for (ClpSplit split : splits) {
                assertEquals(split.getType(), ARCHIVE);
                assertEquals(split.getKqlQuery(), logs.getKqlQuery());
            }
            List<ClpSplit> hdfs = provider.listSplits(layout("hdfs", "prefix/hdfs"));
            assertEquals(hdfs.size(), 1);
            assertEquals(hdfs.get(0).getPath(), "prefix/hdfs/ffeeddcc-bbaa-9988-7766-554433221100");

            // A cached table handle can outlive the dataset.
            db.execute("UPDATE test_datasets SET is_deleted = TRUE WHERE name = 'logs'");
            assertTrue(provider.listSplits(logs).isEmpty());
        }
    }

    @Test
    public void testMissingArchivesTableFailsScan() {
        try (ClpMockMetadataDatabase db = new ClpMockMetadataDatabase()) {
            db.addDataset("logs", "/archives/logs");
            db.execute("DROP TABLE test_archives");
            ClpMySqlSplitProvider provider = new ClpMySqlSplitProvider(db.getConfig());
            assertThrows(
                    PrestoException.class,
                    () -> provider.listSplits(layout("logs", "/archives/logs"))
            );
        }
    }

    private static ClpTableLayoutHandle layout(String dataset, String path) {
        return new ClpTableLayoutHandle(
                new ClpTableHandle(new SchemaTableName(DEFAULT_SCHEMA_NAME, dataset), path),
                Optional.of("level:ERROR")
        );
    }
}
