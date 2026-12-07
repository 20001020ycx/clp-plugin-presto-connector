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
import static com.facebook.presto.plugin.clp.ClpErrorCode.CLP_SPLIT_LISTING_FAILED;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Float;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Integer;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Timestamp;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.VarString;
import static com.google.common.collect.ImmutableList.toImmutableList;
import static com.google.common.collect.ImmutableSet.toImmutableSet;
import static java.nio.charset.StandardCharsets.UTF_8;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertFalse;
import static org.testng.Assert.expectThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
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
import com.facebook.presto.plugin.clp.split.filter.ClpSplitFilterConfig;
import com.facebook.presto.plugin.clp.split.filter.ClpSplitFilterProvider;

/**
 * Covers the timestamp split filters that {@link ClpMySqlSplitFilterProvider} discovers, from the
 * Presto predicate to the archives that {@link ClpMySqlSplitProvider} lists.
 */
@Test(singleThreaded = true)
public class TestClpTimestampSplitFilterDiscovery extends TestClpQueryBase {
    // 2023-01-01 00:00:00.000 UTC in epoch milliseconds
    private static final long JAN_1 = 1672531200000L;
    private static final long DAY = 86_400_000L;

    private static final String TIMESTAMP_COLUMN = clpTimestamp.getColumnName();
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

    @BeforeMethod
    public void setUp() {
        mockMetadataDatabase = ClpMockMetadataDatabase.builder().build();
        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(
                ImmutableList.of(STABLE_KEY_TABLE, EVOLVED_KEY_TABLE)
        );

        // Archives that each cover one day of the timestamp key, and one compressed without a
        // timestamp key.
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
                        columns(TIMESTAMP_COLUMN, Timestamp, "fare", Float),
                        // The field was the timestamp key of some archives and a string in others
                        EVOLVED_KEY_TABLE,
                        columns(TIMESTAMP_COLUMN, Timestamp, TIMESTAMP_COLUMN, VarString)
                )
        );

        splitProvider = new ClpMySqlSplitProvider(createConfig());
    }

    @AfterMethod
    public void tearDown() {
        if (null != mockMetadataDatabase) {
            mockMetadataDatabase.teardown();
        }
    }

    @Test
    public void testStableKeyPrunesArchives() {
        ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig()
        );

        // Half-open interval: an archive that begins at the upper bound is excluded.
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' "
                        + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00.000'",
                "jan_2",
                "no_timestamp"
        );

        // Equality on an archive's exact first and last timestamps.
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "clpTimestamp = TIMESTAMP '2023-01-02 00:00:00.000'",
                "jan_2",
                "no_timestamp"
        );
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "clpTimestamp = TIMESTAMP '2023-01-02 23:59:59.999'",
                "jan_2",
                "no_timestamp"
        );

        // Inclusive bounds that touch two adjacent archives.
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "clpTimestamp BETWEEN TIMESTAMP '2023-01-01 23:59:59.999' "
                        + "AND TIMESTAMP '2023-01-02 00:00:00.000'",
                "jan_1",
                "jan_2",
                "no_timestamp"
        );

        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "clpTimestamp < TIMESTAMP '2023-01-02 00:00:00.000' "
                        + "OR clpTimestamp >= TIMESTAMP '2023-01-03 00:00:00.000'",
                "jan_1",
                "jan_3",
                "no_timestamp"
        );

        // A negation or a predicate on another column doesn't prune.
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "clpTimestamp <> TIMESTAMP '2023-01-02 00:00:00.000'",
                ALL_ARCHIVES.toArray(new String[0])
        );
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                "fare > 0",
                ALL_ARCHIVES.toArray(new String[0])
        );
    }

    @Test
    public void testColumnWithAnotherTypeIsNotDiscovered() {
        ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig()
        );

        assertDiscoveredColumns(filterProvider, EVOLVED_KEY_TABLE);
        assertArchives(
                filterProvider,
                EVOLVED_KEY_TABLE,
                "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' "
                        + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00.000'",
                ALL_ARCHIVES.toArray(new String[0])
        );

        // After a key change, the new key is still discovered when it has no other type.
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(EVOLVED_KEY_TABLE, columns("event.time", Timestamp))
        );
        assertDiscoveredColumns(filterProvider, EVOLVED_KEY_TABLE, "event.time");
    }

    @Test
    public void testTablesWithoutDiscoverableColumns() {
        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(
                ImmutableList.of("no_timestamp_column")
        );
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of("no_timestamp_column", columns("fare", Float))
        );
        ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig()
        );

        assertDiscoveredColumns(filterProvider, "no_timestamp_column");

        // A table without a column_metadata table falls back to scanning every archive.
        assertDiscoveredColumns(filterProvider, "missing_table");
    }

    @Test
    public void testDiscoveryReflectsCurrentMetadata() {
        ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig()
        );
        String predicate = "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' "
                + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00.000'";
        ClpTableLayoutHandle layoutHandle = createLayoutHandle(
                filterProvider,
                STABLE_KEY_TABLE,
                predicate
        );

        // An archive added after discovery is listed if it can match.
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

        // Once an archive adds another type for the column, discovery stops for later scans.
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns(TIMESTAMP_COLUMN, Integer))
        );
        assertDiscoveredColumns(filterProvider, STABLE_KEY_TABLE);
        assertArchives(
                filterProvider,
                STABLE_KEY_TABLE,
                predicate,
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
            ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                    createConfig().setSplitFilterConfig(splitFilterConfig.toString())
            );

            // The configured mapping is used as configured, so it doesn't keep archives without a
            // timestamp.
            assertDiscoveredColumns(filterProvider, STABLE_KEY_TABLE);
            assertArchives(
                    filterProvider,
                    STABLE_KEY_TABLE,
                    "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' "
                            + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00.000'",
                    "jan_2"
            );

            PrestoException exception = expectThrows(
                    PrestoException.class,
                    () -> filterProvider.checkContainsRequiredFilters(
                            ImmutableSet.of(getTableScope(STABLE_KEY_TABLE)),
                            ""
                    )
            );
            assertEquals(
                    exception.getErrorCode(),
                    CLP_MANDATORY_SPLIT_FILTER_NOT_VALID.toErrorCode()
            );
        } finally {
            Files.delete(splitFilterConfig);
        }
    }

    @Test
    public void testDiscoveryCanBeDisabled() {
        ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig().setSplitFilterTimestampDiscoveryEnabled(false)
        );

        assertDiscoveredColumns(filterProvider, STABLE_KEY_TABLE);
        assertArchives(
                filterProvider,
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
        ClpMySqlSplitFilterProvider filterProvider = new ClpMySqlSplitFilterProvider(
                createConfig()
        );
        String tableScope = getTableScope(STABLE_KEY_TABLE);
        List<ClpSplitFilterConfig> discoveredFilters = filterProvider.discoverSplitFilters(
                tableScope
        );

        assertEquals(
                filterProvider.remapSplitFilterPushDownExpression(
                        tableScope,
                        discoveredFilters,
                        "(\"a\\.b\" >= 5)"
                ),
                "((end_timestamp >= 5)) OR (begin_timestamp = 0 AND end_timestamp = 0)"
        );
    }

    @Test
    public void testFailedArchiveListingFailsTheQuery() {
        ClpTableLayoutHandle layoutHandle = new ClpTableLayoutHandle(
                new ClpTableHandle(new SchemaTableName("default", "missing_table"), ""),
                Optional.empty(),
                Optional.empty()
        );

        PrestoException exception = expectThrows(
                PrestoException.class,
                () -> splitProvider.listSplits(layoutHandle)
        );
        assertEquals(exception.getErrorCode(), CLP_SPLIT_LISTING_FAILED.toErrorCode());
    }

    private ClpConfig createConfig() {
        return new ClpConfig().setMetadataDbUrl(mockMetadataDatabase.getUrl()).setMetadataDbUser(
                mockMetadataDatabase.getUsername()
        ).setMetadataDbPassword(mockMetadataDatabase.getPassword()).setMetadataTablePrefix(
                mockMetadataDatabase.getTablePrefix()
        );
    }

    private static ColumnMetadataTableRows columns(Object... namesAndTypes) {
        ImmutableList.Builder<String> names = ImmutableList.builder();
        ImmutableList.Builder<ClpSchemaTreeNodeType> types = ImmutableList.builder();
        for (int i = 0; i < namesAndTypes.length; i += 2) {
            names.add((String)namesAndTypes[i]);
            types.add((ClpSchemaTreeNodeType)namesAndTypes[i + 1]);
        }
        return new ColumnMetadataTableRows(names.build(), types.build());
    }

    private static String getTableScope(String tableName) {
        return "clp.default." + tableName;
    }

    private static void assertDiscoveredColumns(
            ClpSplitFilterProvider filterProvider,
            String tableName,
            String... expectedColumnNames
    ) {
        Set<String> columnNames = filterProvider.discoverSplitFilters(getTableScope(tableName))
                .stream().map(filter -> {
                    assertFalse(filter.required);
                    return filter.columnName;
                }).collect(toImmutableSet());
        assertEquals(columnNames, ImmutableSet.copyOf(expectedColumnNames));
    }

    private void assertArchives(
            ClpSplitFilterProvider filterProvider,
            String tableName,
            String predicate,
            String... expectedArchiveIds
    ) {
        assertEquals(
                listArchives(createLayoutHandle(filterProvider, tableName, predicate)),
                ImmutableSet.copyOf(expectedArchiveIds),
                predicate
        );
    }

    /**
     * Converts {@code predicate} as {@code ClpComputePushDown} does, discovering filters once and
     * using them for both the conversion and the remapping.
     */
    private ClpTableLayoutHandle createLayoutHandle(
            ClpSplitFilterProvider filterProvider,
            String tableName,
            String predicate
    ) {
        String tableScope = getTableScope(tableName);
        List<ClpSplitFilterConfig> discoveredFilters = filterProvider.discoverSplitFilters(
                tableScope
        );
        ClpExpression expression = getRowExpression(predicate, sessionHolder).accept(
                new ClpFilterToKqlConverter(
                        standardFunctionResolution,
                        functionAndTypeManager,
                        variableToColumnHandleMap,
                        filterProvider.getColumnNames(tableScope, discoveredFilters)
                ),
                null
        );
        Optional<String> metadataSql = expression.getMetadataSqlQuery().map(
                sql -> filterProvider.remapSplitFilterPushDownExpression(
                        tableScope,
                        discoveredFilters,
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
        List<String> paths = splitProvider.listSplits(layoutHandle).stream().map(ClpSplit::getPath)
                .collect(toImmutableList());
        return paths.stream().map(path -> path.substring(path.lastIndexOf('/') + 1)).collect(
                toImmutableSet()
        );
    }
}
