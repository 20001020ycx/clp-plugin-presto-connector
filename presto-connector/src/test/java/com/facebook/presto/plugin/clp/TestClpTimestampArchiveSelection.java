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
import static com.facebook.presto.plugin.clp.ClpMetadata.DEFAULT_SCHEMA_NAME;
import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_SUFFIX;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Integer;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.NullValue;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Timestamp;
import static com.google.common.collect.ImmutableSet.toImmutableSet;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertTrue;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.Arrays;
import java.util.Map;
import java.util.Optional;

import com.facebook.presto.common.predicate.Range;
import com.facebook.presto.common.type.TimeZoneKey;
import com.facebook.presto.spi.SchemaTableName;
import com.facebook.presto.sql.relational.RowExpressionDomainTranslator;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableMap;
import org.testng.annotations.AfterClass;
import org.testng.annotations.BeforeClass;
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
    private static final String JAN_2_PREDICATE = "clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00' "
            + "AND clpTimestamp < TIMESTAMP '2023-01-03 00:00:00'";
    private static final String[] ALL_ARCHIVES = {"jan_1", "jan_2", "jan_3", "no_timestamp"};

    private final SessionHolder sessionHolder = new SessionHolder(TimeZoneKey.UTC_KEY);
    private final RowExpressionDomainTranslator translator = new RowExpressionDomainTranslator(
            metadata
    );
    private final ClpFilterToKqlConverter converter = new ClpFilterToKqlConverter(
            standardFunctionResolution,
            functionAndTypeManager,
            variableToColumnHandleMap
    );
    private ClpMockMetadataDatabase db;
    private ClpMySqlSplitProvider splitProvider;

    @BeforeClass
    public void setUp() {
        db = ClpMockMetadataDatabase.builder().build();
        ClpConfig config = new ClpConfig().setMetadataDbUrl(db.getUrl()).setMetadataDbUser(
                db.getUsername()
        ).setMetadataDbPassword(db.getPassword()).setMetadataTablePrefix(db.getTablePrefix());
        splitProvider = new ClpMySqlSplitProvider(config);
    }

    @AfterClass(alwaysRun = true)
    public void tearDown() {
        if (null != db) {
            db.teardown();
        }
    }

    @Test
    public void testRangeExtraction() {
        assertRange(
                "TIMESTAMP '2023-01-02 00:00:00' < clpTimestamp AND isHoliday",
                Range.greaterThan(TIMESTAMP, JAN_2)
        );
        assertRange(
                "NOT (clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00')",
                Range.lessThan(TIMESTAMP, JAN_2)
        );
        assertRange(
                "clpTimestamp = TIMESTAMP '2023-01-01 00:00:00' OR clpTimestamp = TIMESTAMP '2023-01-03 00:00:00'",
                Range.range(TIMESTAMP, JAN_1, true, JAN_3, true)
        );
    }

    @Test
    public void testPredicatesWithoutRange() {
        assertNoRange("isHoliday");
        assertNoRange("clpTimestamp <> TIMESTAMP '2023-01-02 00:00:00'");
        assertNoRange("clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00' OR fare > 0");
        assertNoRange("clpTimestamp >= TIMESTAMP '2023-01-02 00:00:00' OR clpTimestamp IS NULL");
        assertNoRange("fare BETWEEN 1 AND 2");
    }

    @Test
    public void testArchiveBoundaries() {
        String table = "stable_key";
        addDailyArchives(table);
        assertArchives(table, extractRanges(JAN_2_PREDICATE), "jan_2", "no_timestamp");
        assertArchives(
                table,
                extractRanges("clpTimestamp = TIMESTAMP '2023-01-02 00:00:00'"),
                "jan_2",
                "no_timestamp"
        );
        assertArchives(
                table,
                extractRanges(
                        "clpTimestamp BETWEEN TIMESTAMP '2023-01-01 23:59:59.999' AND TIMESTAMP '2023-01-02 00:00:00'"
                ),
                "jan_1",
                "jan_2",
                "no_timestamp"
        );
        assertArchives(
                table,
                extractRanges("clpTimestamp > TIMESTAMP '2023-01-02 23:59:59.999'"),
                "jan_3",
                "no_timestamp"
        );
    }

    @Test
    public void testEligibleTimestampFieldsAsTimestampKeyChanges() {
        String table = "changing_key";
        db.addTableToDatasetsTableIfNotExist(ImmutableList.of(table));
        Range at1000 = Range.equal(TIMESTAMP, 1000L);
        Range at2000 = Range.equal(TIMESTAMP, 2000L);

        addArchive(table, "unkeyed", 0, "timestamp", Integer);
        addArchive(table, "event", 1000, "timestamp", Timestamp);
        assertArchives(table, ImmutableMap.of("timestamp", at2000), "unkeyed", "event");

        // Keeping timestamp as an integer adds no new (field, type) pair.
        addArchive(table, "ingest", 2000, "time.ingest", Timestamp);
        assertArchives(table, ImmutableMap.of("timestamp", at1000), "unkeyed", "event", "ingest");
        assertArchives(table, ImmutableMap.of("time.ingest", at2000), "unkeyed", "ingest");

        // Both the earlier and later archives overlap at 1000, but neither has time.ingest.
        addArchive(table, "latest", 1000, "ts", Timestamp);
        assertArchives(table, ImmutableMap.of("time.ingest", at1000), "unkeyed", "event", "latest");
        assertArchives(table, ImmutableMap.of("ts", at1000), "unkeyed", "event", "latest");
        assertArchives(table, ImmutableMap.of("time.ingest", at2000, "ts", at1000), "unkeyed");
    }

    @Test
    public void testFieldEligibilityCheckedAtSplitListing() {
        String table = "late_change";
        db.addTableToDatasetsTableIfNotExist(ImmutableList.of(table));
        addArchive(table, "original", JAN_1, clpTimestamp.getColumnName(), Timestamp);
        Map<String, Range> plannedRanges = extractRanges(JAN_2_PREDICATE);
        assertArchives(table, plannedRanges);

        addArchive(table, "other_key", JAN_3, "time.ingest", Timestamp);
        addColumn(table, clpTimestamp.getColumnName(), Integer);
        assertArchives(table, plannedRanges, "original", "other_key");
    }

    @Test
    public void testExplicitNullKeepsAllArchives() {
        String table = "explicit_null";
        addDailyArchives(table);
        addColumn(table, clpTimestamp.getColumnName(), NullValue);
        assertArchives(table, extractRanges(JAN_2_PREDICATE), ALL_ARCHIVES);
    }

    @Test
    public void testMissingColumnMetadataKeepsAllArchives() throws SQLException {
        String table = "missing_metadata";
        addDailyArchives(table);
        try (
                Connection connection = DriverManager.getConnection(
                        db.getUrl(),
                        db.getUsername(),
                        db.getPassword()
                );
                Statement statement = connection.createStatement()
        ) {
            statement.execute(
                    "DROP TABLE `" + db.getTablePrefix() + table + COLUMN_METADATA_TABLE_SUFFIX
                            + "`"
            );
        }
        assertArchives(table, extractRanges(JAN_2_PREDICATE), ALL_ARCHIVES);
    }

    @Test
    public void testLiteralFieldPaths() {
        String table = "literal_paths";
        addDailyArchives(table);
        String escapedPath = "user's\\.time";
        addColumn(table, escapedPath, Timestamp);
        Range range = Range.equal(TIMESTAMP, JAN_2);
        assertArchives(table, ImmutableMap.of(escapedPath, range), "jan_2", "no_timestamp");
        assertArchives(table, ImmutableMap.of("unknown", range), ALL_ARCHIVES);
    }

    private void addDailyArchives(String table) {
        db.addTableToDatasetsTableIfNotExist(ImmutableList.of(table));
        ArchivesTableRows archives = new ArchivesTableRows(
                ImmutableList.copyOf(ALL_ARCHIVES),
                ImmutableList.of(JAN_1, JAN_2, JAN_3, 0L),
                ImmutableList.of(JAN_2 - 1, JAN_3 - 1, JAN_3 + DAY - 1, 0L)
        );
        db.addSplits(ImmutableMap.of(table, archives));
        addColumn(table, clpTimestamp.getColumnName(), Timestamp);
    }

    private void addArchive(
            String table,
            String id,
            long time,
            String field,
            ClpSchemaTreeNodeType type
    ) {
        ArchivesTableRows archive = new ArchivesTableRows(
                ImmutableList.of(id),
                ImmutableList.of(time),
                ImmutableList.of(time)
        );
        db.addSplits(ImmutableMap.of(table, archive));
        addColumn(table, field, type);
    }

    private void addColumn(String table, String field, ClpSchemaTreeNodeType type) {
        ColumnMetadataTableRows column = new ColumnMetadataTableRows(
                ImmutableList.of(field),
                ImmutableList.of(type)
        );
        db.addColumnMetadata(ImmutableMap.of(table, column));
    }

    private Map<String, Range> extractRanges(String predicate) {
        return ClpTimestampRangeExtractor.extract(
                translator,
                sessionHolder.getConnectorSession(),
                getRowExpression(predicate, sessionHolder),
                converter
        );
    }

    private void assertRange(String predicate, Range expected) {
        assertEquals(
                extractRanges(predicate),
                ImmutableMap.of(clpTimestamp.getColumnName(), expected),
                predicate
        );
    }

    private void assertNoRange(String predicate) {
        assertTrue(extractRanges(predicate).isEmpty(), predicate);
    }

    private void assertArchives(String table, Map<String, Range> ranges, String... expectedIds) {
        ClpTableHandle handle = new ClpTableHandle(
                new SchemaTableName(DEFAULT_SCHEMA_NAME, table),
                table
        );
        ClpTableLayoutHandle layout = new ClpTableLayoutHandle(handle, Optional.empty(), ranges);
        assertEquals(
                splitProvider.listSplits(layout).stream().map(ClpSplit::getPath).collect(
                        toImmutableSet()
                ),
                Arrays.stream(expectedIds).map(id -> table + "/" + id).collect(toImmutableSet()),
                ranges.toString()
        );
    }
}
