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

import static com.facebook.presto.common.type.TimestampType.TIMESTAMP;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Integer;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.NullValue;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Timestamp;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.VarString;
import static com.google.common.collect.ImmutableSet.toImmutableSet;
import static org.testng.Assert.assertEquals;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.Collections;
import java.util.Map;
import java.util.Optional;
import java.util.Set;

import com.facebook.presto.common.predicate.Range;
import com.facebook.presto.common.type.TimeZoneKey;
import com.facebook.presto.spi.SchemaTableName;
import com.facebook.presto.sql.relational.RowExpressionDomainTranslator;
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
import com.facebook.presto.plugin.clp.optimization.ClpTimestampRangeExtractor;
import com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider;

@Test(singleThreaded = true)
public class TestClpTimestampArchiveSelection extends TestClpQueryBase {
    private static final long DAY = 86_400_000L;
    private static final long JAN_1 = 1672531200000L;
    private static final long JAN_2 = JAN_1 + DAY;
    private static final long JAN_3 = JAN_2 + DAY;
    private static final long JAN_5 = JAN_3 + 2 * DAY;

    private static final String TIMESTAMP_COLUMN = clpTimestamp.getColumnName();
    private static final String JAN_2_PREDICATE
            = "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' "
                    + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00.000'";
    private static final String STABLE_KEY_TABLE = "stable_key";
    private static final String EVOLVED_KEY_TABLE = "evolved_key";
    private static final String[] ALL_ARCHIVES = {"jan_1", "jan_2", "jan_3", "no_timestamp"};

    private final SessionHolder sessionHolder = new SessionHolder(TimeZoneKey.UTC_KEY);
    private ClpMockMetadataDatabase mockMetadataDatabase;
    private ClpMySqlSplitProvider splitProvider;

    @BeforeMethod
    public void setUp() {
        mockMetadataDatabase = ClpMockMetadataDatabase.builder().build();
        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(
                ImmutableList.of(STABLE_KEY_TABLE, EVOLVED_KEY_TABLE)
        );

        ArchivesTableRows archives = new ArchivesTableRows(
                ImmutableList.copyOf(ALL_ARCHIVES),
                ImmutableList.of(JAN_1, JAN_2, JAN_3, 0L),
                ImmutableList.of(JAN_2 - 1, JAN_3 - 1, JAN_3 + DAY - 1, 0L)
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

        splitProvider = new ClpMySqlSplitProvider(
                new ClpConfig().setMetadataDbUrl(mockMetadataDatabase.getUrl()).setMetadataDbUser(
                        mockMetadataDatabase.getUsername()
                ).setMetadataDbPassword(mockMetadataDatabase.getPassword()).setMetadataTablePrefix(
                        mockMetadataDatabase.getTablePrefix()
                )
        );
    }

    @AfterMethod
    public void tearDown() {
        if (null != mockMetadataDatabase) {
            mockMetadataDatabase.teardown();
        }
    }

    @Test
    public void testRangeExtraction() {
        assertRange(JAN_2_PREDICATE, Range.range(TIMESTAMP, JAN_2, true, JAN_3, false));
        assertRange(
                "clpTimestamp = TIMESTAMP '2023-01-02 00:00:00.000'",
                Range.equal(TIMESTAMP, JAN_2)
        );
        assertRange(
                "clpTimestamp BETWEEN TIMESTAMP '2023-01-02 00:00:00.000' "
                        + "AND TIMESTAMP '2023-01-03 00:00:00.000'",
                Range.range(TIMESTAMP, JAN_2, true, JAN_3, true)
        );
        assertRange(
                "TIMESTAMP '2023-01-02 00:00:00.000' < clpTimestamp AND fare > 0",
                Range.greaterThan(TIMESTAMP, JAN_2)
        );
        assertRange(
                "NOT (clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000')",
                Range.lessThan(TIMESTAMP, JAN_2)
        );

        // Disjoint ranges are widened to the single range that spans them.
        assertRange(
                "clpTimestamp = TIMESTAMP '2023-01-01 00:00:00.000' "
                        + "OR clpTimestamp = TIMESTAMP '2023-01-03 00:00:00.000'",
                Range.range(TIMESTAMP, JAN_1, true, JAN_3, true)
        );
    }

    @Test
    public void testPredicatesWithoutRange() {
        // A row on any other day matches, and those rows span every archive.
        assertNoRange("clpTimestamp <> TIMESTAMP '2023-01-02 00:00:00.000'");
        assertNoRange(
                "clpTimestamp < TIMESTAMP '2023-01-02 00:00:00.000' "
                        + "OR clpTimestamp >= TIMESTAMP '2023-01-03 00:00:00.000'"
        );

        // A row can match without satisfying the timestamp comparison.
        assertNoRange("clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' OR fare > 0");
        assertNoRange(
                "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00.000' OR clpTimestamp IS NULL"
        );

        assertNoRange("fare BETWEEN 1 AND 2");
    }

    @Test
    public void testStableKeySkipsArchives() {
        assertArchives(STABLE_KEY_TABLE, JAN_2_PREDICATE, "jan_2", "no_timestamp");

        // The first and last timestamps in an archive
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
                "clpTimestamp > TIMESTAMP '2023-01-02 23:59:59.999'",
                "jan_3",
                "no_timestamp"
        );

        assertArchives(
                STABLE_KEY_TABLE,
                "clpTimestamp <> TIMESTAMP '2023-01-02 00:00:00.000'",
                ALL_ARCHIVES
        );
    }

    @Test
    public void testFieldWithAnotherTypeKeepsAllArchives() {
        assertArchives(EVOLVED_KEY_TABLE, JAN_2_PREDICATE, ALL_ARCHIVES);

        // An explicit null is recorded as a type of its own.
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns(TIMESTAMP_COLUMN, NullValue))
        );
        assertArchives(STABLE_KEY_TABLE, JAN_2_PREDICATE, ALL_ARCHIVES);
    }

    @Test
    public void testNumericAccessToTimestampKeyKeepsAllArchives() {
        // CLP_GET_DOUBLE('fare') would read numbers stored at a path that is a timestamp key in
        // other archives. The numbers are unrelated to the archive bounds.
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns("fare", Timestamp))
        );
        assertArchives(STABLE_KEY_TABLE, "fare BETWEEN 1 AND 2", ALL_ARCHIVES);
        assertArchives(STABLE_KEY_TABLE, "fare = 1", ALL_ARCHIVES);
    }

    /**
     * Follows one dataset through four batches that change the timestamp key: none,
     * {@code timestamp}, {@code time.ingest}, then {@code ts}.
     */
    @Test
    public void testTimestampKeyHistory() {
        String table = "key_history";
        Map<String, Range> timestampOnMonday = ImmutableMap.of("timestamp", day(JAN_2));
        Map<String, Range> timeIngestOnMonday = ImmutableMap.of("time.ingest", day(JAN_2));
        Map<String, Range> timeIngestOnThursday = ImmutableMap.of("time.ingest", day(JAN_5));
        Map<String, Range> tsOnMonday = ImmutableMap.of("ts", day(JAN_2));
        mockMetadataDatabase.addTableToDatasetsTableIfNotExist(ImmutableList.of(table));

        // Batch 1 has no timestamp key, so "timestamp" is an integer.
        addBatch(table, "batch_1", 0, 0, columns("timestamp", Integer));
        assertArchives(table, timestampOnMonday, "batch_1");

        // Batch 2 designates "timestamp", which now has two recorded types.
        addBatch(table, "batch_2", JAN_2, JAN_2 + 1000, columns("timestamp", Timestamp));
        assertArchives(table, day(JAN_5), "timestamp", "batch_1", "batch_2");

        // Batch 3 switches to "time.ingest" and keeps Monday's "timestamp" as an integer. Its
        // bounds describe Thursday, so they must not be applied to "timestamp".
        addBatch(table, "batch_3", JAN_5, JAN_5 + 1000, columns("time.ingest", Timestamp));
        assertArchives(table, timestampOnMonday, "batch_1", "batch_2", "batch_3");
        assertArchives(table, timeIngestOnThursday, "batch_1", "batch_3");

        // Batch 4 switches to "ts" and drops "time.ingest". Both remain usable: an archive from
        // batch 2 or 4 that overlaps Monday is scanned, but none of its rows has "time.ingest".
        addBatch(table, "batch_4", JAN_2, JAN_2 + 1000, columns("ts", Timestamp));
        assertArchives(table, timestampOnMonday, "batch_1", "batch_2", "batch_3", "batch_4");
        assertArchives(table, timeIngestOnThursday, "batch_1", "batch_3");
        assertArchives(table, timeIngestOnMonday, "batch_1", "batch_2", "batch_4");
        assertArchives(table, tsOnMonday, "batch_1", "batch_2", "batch_4");

        // No row has both keys, so only the archive without bounds remains. The range on
        // "timestamp" is ignored.
        assertArchives(
                table,
                ImmutableMap.of(
                        "time.ingest",
                        day(JAN_5),
                        "ts",
                        day(JAN_2),
                        "timestamp",
                        day(JAN_3)
                ),
                "batch_1"
        );
    }

    @Test
    public void testKeyChangeAfterPlanning() {
        Map<String, Range> plannedRanges = extractRanges(JAN_2_PREDICATE);
        assertArchives(STABLE_KEY_TABLE, plannedRanges, "jan_2", "no_timestamp");

        // Before the splits are listed, a batch arrives that uses another key and keeps
        // clpTimestamp as an integer. Its bounds describe the other key.
        addBatch(
                STABLE_KEY_TABLE,
                "other_key",
                JAN_5,
                JAN_5 + 1000,
                columns(TIMESTAMP_COLUMN, Integer)
        );
        assertArchives(
                STABLE_KEY_TABLE,
                plannedRanges,
                "jan_1",
                "jan_2",
                "jan_3",
                "no_timestamp",
                "other_key"
        );
    }

    @Test
    public void testMissingColumnMetadataKeepsAllArchives() throws SQLException {
        try (
                Connection connection = DriverManager.getConnection(
                        mockMetadataDatabase.getUrl(),
                        mockMetadataDatabase.getUsername(),
                        mockMetadataDatabase.getPassword()
                );
                Statement statement = connection.createStatement()
        ) {
            statement.execute(
                    "DROP TABLE `" + mockMetadataDatabase.getTablePrefix() + STABLE_KEY_TABLE
                            + "_column_metadata`"
            );
        }

        assertArchives(STABLE_KEY_TABLE, JAN_2_PREDICATE, ALL_ARCHIVES);
    }

    @Test
    public void testFieldPathIsNotInterpretedAsSql() {
        // The indexer stores the key "a.b" as "a\.b".
        String escapedPath = "a\\.b";
        String quotedPath = "x') OR ('1' = '1";
        mockMetadataDatabase.addColumnMetadata(
                ImmutableMap.of(STABLE_KEY_TABLE, columns(escapedPath, Timestamp))
        );

        assertArchives(STABLE_KEY_TABLE, day(JAN_2), escapedPath, "jan_2", "no_timestamp");
        assertArchives(STABLE_KEY_TABLE, day(JAN_2), quotedPath, ALL_ARCHIVES);
    }

    private static ColumnMetadataTableRows columns(String name, ClpSchemaTreeNodeType... types) {
        return new ColumnMetadataTableRows(
                Collections.nCopies(types.length, name),
                ImmutableList.copyOf(types)
        );
    }

    private static Range day(long begin) {
        return Range.range(TIMESTAMP, begin, true, begin + DAY, false);
    }

    /**
     * Registers an archive, then indexes the fields it adds to the dataset.
     */
    private void addBatch(
            String table,
            String archiveId,
            long beginTimestamp,
            long endTimestamp,
            ColumnMetadataTableRows newColumns
    ) {
        mockMetadataDatabase.addSplits(
                ImmutableMap.of(
                        table,
                        new ArchivesTableRows(
                                ImmutableList.of(archiveId),
                                ImmutableList.of(beginTimestamp),
                                ImmutableList.of(endTimestamp)
                        )
                )
        );
        mockMetadataDatabase.addColumnMetadata(ImmutableMap.of(table, newColumns));
    }

    private Map<String, Range> extractRanges(String predicate) {
        return ClpTimestampRangeExtractor.extract(
                new RowExpressionDomainTranslator(metadata),
                sessionHolder.getConnectorSession(),
                getRowExpression(predicate, sessionHolder),
                new ClpFilterToKqlConverter(
                        standardFunctionResolution,
                        functionAndTypeManager,
                        variableToColumnHandleMap
                )
        );
    }

    private void assertRange(String predicate, Range expectedRange) {
        assertEquals(
                extractRanges(predicate),
                ImmutableMap.of(TIMESTAMP_COLUMN, expectedRange),
                predicate
        );
    }

    private void assertNoRange(String predicate) {
        assertEquals(extractRanges(predicate), ImmutableMap.of(), predicate);
    }

    private void assertArchives(String table, String predicate, String... expectedArchiveIds) {
        assertArchives(table, extractRanges(predicate), expectedArchiveIds);
    }

    private void assertArchives(
            String table,
            Range range,
            String path,
            String... expectedArchiveIds
    ) {
        assertArchives(table, ImmutableMap.of(path, range), expectedArchiveIds);
    }

    private void assertArchives(
            String table,
            Map<String, Range> timestampRanges,
            String... expectedArchiveIds
    ) {
        ClpTableLayoutHandle layoutHandle = new ClpTableLayoutHandle(
                new ClpTableHandle(new SchemaTableName("default", table), ""),
                Optional.empty(),
                Optional.empty(),
                timestampRanges
        );
        Set<String> archiveIds = splitProvider.listSplits(layoutHandle).stream().map(
                ClpSplit::getPath
        ).map(path -> path.substring(path.lastIndexOf('/') + 1)).collect(toImmutableSet());
        assertEquals(
                archiveIds,
                ImmutableSet.copyOf(expectedArchiveIds),
                timestampRanges.toString()
        );
    }
}
