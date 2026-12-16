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

import static com.facebook.presto.plugin.clp.ClpErrorCode.CLP_MANDATORY_SPLIT_FILTER_NOT_VALID;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Float;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Integer;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Timestamp;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.VarString;
import static com.google.common.collect.ImmutableSet.toImmutableSet;
import static java.nio.charset.StandardCharsets.UTF_8;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.expectThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Collections;
import java.util.List;
import java.util.Optional;
import java.util.Set;

import com.facebook.presto.common.type.TimeZoneKey;
import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableMap;
import com.google.common.collect.ImmutableSet;
import org.testng.annotations.AfterMethod;
import org.testng.annotations.BeforeMethod;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType;
import com.facebook.presto.plugin.clp.mockdb.ClpMockMetadataDatabase;
import com.facebook.presto.plugin.clp.mockdb.table.ArchivesTableRows;
import com.facebook.presto.plugin.clp.mockdb.table.ColumnMetadataTableRows;
import com.facebook.presto.plugin.clp.optimization.ClpFilterToKqlConverter;
import com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider;
import com.facebook.presto.plugin.clp.split.filter.ClpMySqlSplitFilterProvider;

@Test(singleThreaded = true)
public class TestClpTimestampSplitFilterDiscovery extends TestClpQueryBase {
    private static final long JAN_1 = 1672531200000L;
    private static final long DAY = 86_400_000L;

    private static final String TIMESTAMP_COLUMN = clpTimestamp.getColumnName();
    private static final String JAN_2_RANGE = "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' "
            + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00.000'";
    private static final String STABLE_KEY_TABLE = "stable_key";
    private static final String EVOLVED_KEY_TABLE = "evolved_key";
    private static final List<String> ALL_ARCHIVES = ImmutableList.of(
            "jan_1",
            "jan_2",
            "jan_3",
            "no_timestamp"
    );

    private final SessionHolder sessionHolder = new SessionHolder(TimeZoneKey.UTC_KEY);
    private ClpMockMetadataDatabase mockMetadataDatabase;
    private ClpMySqlSplitProvider splitProvider;
    private ClpMySqlSplitFilterProvider filterProvider;

    @BeforeMethod
    public void setUp() {
        mockMetadataDatabase = ClpMockMetadataDatabase.builder().build();
        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(
                ImmutableList.of(STABLE_KEY_TABLE, EVOLVED_KEY_TABLE)
        );

        ArchivesTableRows archives = new ArchivesTableRows(
                ALL_ARCHIVES,
                ImmutableList.of(JAN_1, JAN_1 + DAY, JAN_1 + 2 * DAY, 0L),
                ImmutableList.of(JAN_1 + DAY - 1, JAN_1 + 2 * DAY - 1, JAN_1 + 3 * DAY - 1, 0L)
        );
        mockMetadataDatabase.addSplits(
                ImmutableMap.of(STABLE_KEY_TABLE, archives, EVOLVED_KEY_TABLE, archives)
        );

        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(
                        STABLE_KEY_TABLE,
                        columns(TIMESTAMP_COLUMN, Timestamp),
                        EVOLVED_KEY_TABLE,
                        columns(TIMESTAMP_COLUMN, Timestamp, VarString)
                )
        );

        splitProvider = new ClpMySqlSplitProvider(createConfig());
        filterProvider = new ClpMySqlSplitFilterProvider(createConfig());
    }

    @AfterMethod
    public void tearDown() {
        if (null != mockMetadataDatabase) {
            mockMetadataDatabase.teardown();
        }
    }

    @Test
    public void testStableKeyPrunesArchives() {
        assertArchives(STABLE_KEY_TABLE, JAN_2_RANGE, "jan_2", "no_timestamp");

        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp = TIMESTAMP '2023-01-02 00:00:00.000'",
                "jan_2",
                "no_timestamp"
        );
        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp = TIMESTAMP '2023-01-02 23:59:59.999'",
                "jan_2",
                "no_timestamp"
        );

        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp BETWEEN TIMESTAMP '2023-01-01 23:59:59.999' "
                        + "AND TIMESTAMP '2023-01-02 00:00:00.000'",
                "jan_1",
                "jan_2",
                "no_timestamp"
        );

        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp < TIMESTAMP '2023-01-02 00:00:00.000' "
                        + "OR clpTimestamp >= TIMESTAMP '2023-01-03 00:00:00.000'",
                "jan_1",
                "jan_3",
                "no_timestamp"
        );
    }

    @Test
    public void testPredicatesThatCannotPrune() {
        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp <> TIMESTAMP '2023-01-02 00:00:00.000'",
                ALL_ARCHIVES.toArray(new String[0])
        );
        assertArchives(STABLE_KEY_TABLE, "fare > 0", ALL_ARCHIVES.toArray(new String[0]));
    }

    @Test
    public void testNumericAccessToTimestampPathDoesNotPrune() {
        // A typed accessor can request a numeric value at the same path as a timestamp key.
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns("fare", Timestamp))
        );
        assertDiscoveredColumns(STABLE_KEY_TABLE, TIMESTAMP_COLUMN, "fare");
        assertArchives(
                STABLE_KEY_TABLE,
                "fare BETWEEN 1 AND 2",
                ALL_ARCHIVES.toArray(new String[0])
        );
        assertArchives(STABLE_KEY_TABLE, "fare = 1", ALL_ARCHIVES.toArray(new String[0]));
    }

    @Test
    public void testColumnWithAnotherTypeIsNotDiscovered() {
        assertDiscoveredColumns(EVOLVED_KEY_TABLE);
        assertArchives(EVOLVED_KEY_TABLE, JAN_2_RANGE, ALL_ARCHIVES.toArray(new String[0]));

        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(EVOLVED_KEY_TABLE, columns("event.time", Timestamp))
        );
        assertDiscoveredColumns(EVOLVED_KEY_TABLE, "event.time");
    }

    @Test
    public void testTablesWithoutDiscoverableColumns() {
        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(
                ImmutableList.of("no_timestamp_column")
        );
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of("no_timestamp_column", columns("fare", Float))
        );

        assertDiscoveredColumns("no_timestamp_column");

        assertDiscoveredColumns("missing_table");
    }

    @Test
    public void testDiscoveryReflectsCurrentMetadata() {
        ClpTableLayoutHandle layoutHandle = createLayoutHandle(STABLE_KEY_TABLE, JAN_2_RANGE);

        // Ingestion can finish between planning and split listing.
        mockMetadataDatabase.addSplits(
                ImmutableMap.of(
                        STABLE_KEY_TABLE,
                        new ArchivesTableRows(
                                ImmutableList.of("late_jan_2"),
                                ImmutableList.of(JAN_1 + DAY + 1000),
                                ImmutableList.of(JAN_1 + DAY + 2000)
                        )
                )
        );
        assertEquals(
                listArchives(layoutHandle),
                ImmutableSet.of("jan_2", "late_jan_2", "no_timestamp")
        );

        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns(TIMESTAMP_COLUMN, Integer))
        );
        assertDiscoveredColumns(STABLE_KEY_TABLE);
        assertArchives(
                STABLE_KEY_TABLE,
                JAN_2_RANGE,
                "jan_1",
                "jan_2",
                "jan_3",
                "late_jan_2",
                "no_timestamp"
        );
    }

    @Test
    public void testConfiguredMappingTakesPrecedence() throws IOException {
        Path splitFilterConfig = Files.createTempFile("split-filter", ".json");
        try {
            Files.write(
                    splitFilterConfig,
                    ("{\"clp.default.stable_key\": [{\"columnName\": \"clpTimestamp\", "
                            + "\"customOptions\": {\"rangeMapping\": {"
                            + "\"lowerBound\": \"begin_timestamp\", "
                            + "\"upperBound\": \"end_timestamp\"}}, \"required\": true}]}")
                            .getBytes(UTF_8)
            );
            filterProvider = new ClpMySqlSplitFilterProvider(
                    createConfig().setSplitFilterConfig(splitFilterConfig.toString())
            );

            assertDiscoveredColumns(STABLE_KEY_TABLE);
            assertArchives(STABLE_KEY_TABLE, JAN_2_RANGE, "jan_2");

            filterProvider = new ClpMySqlSplitFilterProvider(
                    createConfig().setSplitFilterConfig(splitFilterConfig.toString())
                            .setMetadataTablePrefix("missing_")
            );
            assertArchives(STABLE_KEY_TABLE, JAN_2_RANGE, "jan_2");
            for (
                String predicate : ImmutableList.of(
                        "fare > 0",
                        "clpTimestamp <> TIMESTAMP '2023-01-02 00:00:00.000'"
                )
            ) {
                PrestoException exception = expectThrows(
                        PrestoException.class,
                        () -> createLayoutHandle(STABLE_KEY_TABLE, predicate)
                );
                assertEquals(
                        exception.getErrorCode(),
                        CLP_MANDATORY_SPLIT_FILTER_NOT_VALID.toErrorCode()
                );
            }
        } finally {
            Files.delete(splitFilterConfig);
        }
    }

    @Test
    public void testDiscoveryCanBeDisabled() {
        filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig().setSplitFilterTimestampDiscoveryEnabled(false)
        );

        assertDiscoveredColumns(STABLE_KEY_TABLE);
        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp = TIMESTAMP '2023-01-02 00:00:00.000'",
                ALL_ARCHIVES.toArray(new String[0])
        );
    }

    @Test
    public void testDiscoveredColumnWithEscapedName() {
        // The indexer escapes a '.' within a key, so the key "a.b" is stored as "a\.b".
        String escapedColumnName = "a\\.b";
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns(escapedColumnName, Timestamp))
        );
        String tableScope = getTableScope(STABLE_KEY_TABLE);
        Set<String> discoveredColumns = filterProvider.discoverTimestampColumns(tableScope);

        assertEquals(
                filterProvider.remapSplitFilterPushDownExpression(
                        tableScope,
                        discoveredColumns,
                        "(\"a\\.b\" >= 5)"
                ),
                "((end_timestamp >= 5)) OR (begin_timestamp = 0 AND end_timestamp = 0)"
        );
    }

    private ClpConfig createConfig() {
        return new ClpConfig().setMetadataDbUrl(mockMetadataDatabase.getUrl()).setMetadataDbUser(
                mockMetadataDatabase.getUsername()
        ).setMetadataDbPassword(mockMetadataDatabase.getPassword()).setMetadataTablePrefix(
                mockMetadataDatabase.getTablePrefix()
        );
    }

    private static ColumnMetadataTableRows columns(String name, ClpSchemaTreeNodeType... types) {
        return new ColumnMetadataTableRows(
                Collections.nCopies(types.length, name),
                ImmutableList.copyOf(types)
        );
    }

    private static String getTableScope(String tableName) {
        return "clp.default." + tableName;
    }

    private void assertDiscoveredColumns(String tableName, String... expectedColumnNames) {
        assertEquals(
                filterProvider.discoverTimestampColumns(getTableScope(tableName)),
                ImmutableSet.copyOf(expectedColumnNames)
        );
    }

    private void assertArchives(String tableName, String predicate, String... expectedArchiveIds) {
        assertEquals(
                listArchives(createLayoutHandle(tableName, predicate)),
                ImmutableSet.copyOf(expectedArchiveIds),
                predicate
        );
    }

    private ClpTableLayoutHandle createLayoutHandle(String tableName, String predicate) {
        String tableScope = getTableScope(tableName);
        Set<String> discoveredColumns = filterProvider.discoverTimestampColumns(tableScope);
        ClpExpression expression = getRowExpression(predicate, sessionHolder).accept(
                new ClpFilterToKqlConverter(
                        standardFunctionResolution,
                        functionAndTypeManager,
                        variableToColumnHandleMap,
                        filterProvider.getColumnNames(tableScope),
                        discoveredColumns
                ),
                null
        );
        filterProvider.checkContainsRequiredFilters(
                ImmutableSet.of(tableScope),
                expression.getMetadataSqlQuery().orElse("")
        );
        Optional<String> metadataSql = expression.getMetadataSqlQuery().map(
                sql -> filterProvider.remapSplitFilterPushDownExpression(
                        tableScope,
                        discoveredColumns,
                        sql
                )
        );
        return new ClpTableLayoutHandle(
                new ClpTableHandle(new SchemaTableName("default", tableName), ""),
                expression.getPushDownExpression(),
                metadataSql
        );
    }

    private Set<String> listArchives(ClpTableLayoutHandle layoutHandle) {
        return splitProvider.listSplits(layoutHandle).stream().map(ClpSplit::getPath).map(
                path -> path.substring(path.lastIndexOf('/') + 1)
        ).collect(toImmutableSet());
    }
}
