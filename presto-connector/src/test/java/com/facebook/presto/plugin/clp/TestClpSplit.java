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
import static com.facebook.presto.plugin.clp.ClpMetadataDbSetUp.ARCHIVES_STORAGE_DIRECTORY_BASE;
import static com.google.common.collect.ImmutableList.toImmutableList;
import static java.lang.String.format;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertThrows;

import java.util.List;
import java.util.Map;
import java.util.Optional;

import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableMap;
import org.testng.annotations.AfterMethod;
import org.testng.annotations.BeforeMethod;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.mockdb.ClpMockMetadataDatabase;
import com.facebook.presto.plugin.clp.mockdb.table.ArchivesTableRows;
import com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider;
import com.facebook.presto.plugin.clp.split.ClpSplitProvider;

@Test(singleThreaded = true)
public class TestClpSplit {
    private ClpMockMetadataDatabase mockMetadataDatabase;
    private ClpSplitProvider clpSplitProvider;
    private Map<String, ArchivesTableRows> tableSplits;

    @BeforeMethod
    public void setUp() {
        mockMetadataDatabase = ClpMockMetadataDatabase.builder().build();
        ImmutableList.Builder<String> tableNamesBuilder = ImmutableList.builder();
        ImmutableMap.Builder<String, ArchivesTableRows> splitsMapBuilder = ImmutableMap.builder();

        int numTables = 3;
        int numSplitsPerTable = 10;

        for (int i = 0; i < numTables; i++) {
            String tableName = "test_split_" + i;
            tableNamesBuilder.add(tableName);

            ImmutableList.Builder<String> idsBuilder = ImmutableList.builder();
            ImmutableList.Builder<Long> beginTimestampsBuilder = ImmutableList.builder();
            ImmutableList.Builder<Long> endTimestampsBuilder = ImmutableList.builder();
            for (int j = 0; j < numSplitsPerTable; j++) {
                // We generate synthetic begin_timestamp and end_timestamp values for each split
                // by offsetting two base timestamps (1700000000000L and 1705000000000L) with a
                // fixed increment per split (10^10 * j).
                idsBuilder.add(format("id_%s", j));
                beginTimestampsBuilder.add(1700000000000L + 10000000000L * j);
                endTimestampsBuilder.add(1705000000000L + 10000000000L * j);
            }
            splitsMapBuilder.put(
                    tableName,
                    new ArchivesTableRows(
                            idsBuilder.build(),
                            beginTimestampsBuilder.build(),
                            endTimestampsBuilder.build()
                    )
            );
        }

        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(tableNamesBuilder.build());
        tableSplits = splitsMapBuilder.build();
        mockMetadataDatabase.addSplits(tableSplits);
        ClpConfig config = new ClpConfig().setPolymorphicTypeEnabled(true).setMetadataDbUrl(
                mockMetadataDatabase.getUrl()
        ).setMetadataDbUser(mockMetadataDatabase.getUsername()).setMetadataDbPassword(
                mockMetadataDatabase.getPassword()
        ).setMetadataTablePrefix(mockMetadataDatabase.getTablePrefix());
        clpSplitProvider = new ClpMySqlSplitProvider(config);
    }

    @AfterMethod
    public void tearDown() {
        if (null != mockMetadataDatabase) {
            mockMetadataDatabase.teardown();
        }
    }

    @Test
    public void testMissingLegacyArchivesTableFailsScan() {
        ClpTableLayoutHandle layout = new ClpTableLayoutHandle(
                new ClpTableHandle(
                        new SchemaTableName(DEFAULT_SCHEMA_NAME, "missing"),
                        ARCHIVES_STORAGE_DIRECTORY_BASE + "missing"
                ),
                Optional.empty()
        );
        assertThrows(PrestoException.class, () -> clpSplitProvider.listSplits(layout));
    }

    @Test
    public void testListSplits() {
        for (Map.Entry<String, ArchivesTableRows> entry : tableSplits.entrySet()) {
            String tableName = entry.getKey();
            String tablePath = ARCHIVES_STORAGE_DIRECTORY_BASE + tableName;
            ClpTableLayoutHandle layout = new ClpTableLayoutHandle(
                    new ClpTableHandle(
                            new SchemaTableName(DEFAULT_SCHEMA_NAME, tableName),
                            tablePath
                    ),
                    Optional.empty()
            );
            List<String> expectedPaths = entry.getValue().getIds().stream().map(
                    id -> tablePath + "/" + id
            ).collect(toImmutableList());
            List<String> actualPaths = clpSplitProvider.listSplits(layout).stream().map(
                    ClpSplit::getPath
            ).collect(toImmutableList());
            assertEquals(actualPaths, expectedPaths);
        }
    }
}
