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
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Integer;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.NullValue;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Timestamp;
import static com.google.common.collect.ImmutableSet.toImmutableSet;
import static java.nio.charset.StandardCharsets.UTF_8;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertTrue;

import java.util.Arrays;
import java.util.Map;
import java.util.Optional;
import java.util.UUID;

import com.facebook.presto.common.predicate.Range;
import com.facebook.presto.common.type.TimeZoneKey;
import com.facebook.presto.spi.SchemaTableName;
import com.facebook.presto.sql.relational.RowExpressionDomainTranslator;
import com.google.common.collect.ImmutableMap;
import org.testng.annotations.AfterMethod;
import org.testng.annotations.BeforeMethod;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType;
import com.facebook.presto.plugin.clp.mockdb.ClpMockMetadataDatabase;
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

    @BeforeMethod
    public void setUp() {
        db = new ClpMockMetadataDatabase();
        splitProvider = new ClpMySqlSplitProvider(db.getConfig());
    }

    @AfterMethod(alwaysRun = true)
    public void tearDown() {
        if (null != db) {
            db.close();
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
    public void testSharedTimestampEligibilityAndBoundsAreDatasetScoped() {
        String path = "événement.ts";
        db.addDataset("stable", "stable");
        db.addDataset("mixed", "mixed");
        db.addColumn("stable", path, Timestamp);
        db.addColumn("mixed", path, Timestamp);
        db.addColumn("mixed", path, Integer);
        db.addArchive("stable", uuid("overlap"), 500, 1000);
        db.addArchive("stable", uuid("later"), 2000, 2500);
        db.addArchive("stable", uuid("unknown"), 0, 0);
        db.addArchive("mixed", uuid("other_unknown"), 0, 0);
        db.addArchive("mixed", uuid("other_later"), 2000, 2500);

        Map<String, Range> ranges = ImmutableMap.of(
                path,
                Range.range(TIMESTAMP, 1000L, true, 2000L, false)
        );
        assertArchives("stable", ranges, "overlap", "unknown");
        assertArchives("mixed", ranges, "other_unknown", "other_later");
    }

    @Test
    public void testEligibleTimestampFieldsAsTimestampKeyChanges() {
        String table = "changing_key";
        db.addDataset(table, table);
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
        db.addDataset(table, table);
        addArchive(table, "original", JAN_1, clpTimestamp.getColumnName(), Timestamp);
        Map<String, Range> plannedRanges = extractRanges(JAN_2_PREDICATE);
        assertArchives(table, plannedRanges);

        addArchive(table, "other_key", JAN_3, "time.ingest", Timestamp);
        db.addColumn(table, clpTimestamp.getColumnName(), Integer);
        assertArchives(table, plannedRanges, "original", "other_key");
    }

    @Test
    public void testExplicitNullKeepsAllArchives() {
        String table = "explicit_null";
        addDailyArchives(table);
        db.addColumn(table, clpTimestamp.getColumnName(), NullValue);
        assertArchives(table, extractRanges(JAN_2_PREDICATE), ALL_ARCHIVES);
    }

    @Test
    public void testMissingColumnMetadataKeepsAllArchives() {
        String table = "missing_metadata";
        addDailyArchives(table);
        db.execute("DROP TABLE test_column_metadata");
        assertArchives(table, extractRanges(JAN_2_PREDICATE), ALL_ARCHIVES);
    }

    @Test
    public void testLiteralFieldPaths() {
        String table = "literal_paths";
        addDailyArchives(table);
        String escapedPath = "user's\\.time";
        db.addColumn(table, escapedPath, Timestamp);
        Range range = Range.equal(TIMESTAMP, JAN_2);
        assertArchives(table, ImmutableMap.of(escapedPath, range), "jan_2", "no_timestamp");
        assertArchives(table, ImmutableMap.of("unknown", range), ALL_ARCHIVES);
    }

    private void addDailyArchives(String table) {
        db.addDataset(table, table);
        db.addArchive(table, uuid("jan_1"), JAN_1, JAN_2 - 1);
        db.addArchive(table, uuid("jan_2"), JAN_2, JAN_3 - 1);
        db.addArchive(table, uuid("jan_3"), JAN_3, JAN_3 + DAY - 1);
        db.addArchive(table, uuid("no_timestamp"), 0, 0);
        db.addColumn(table, clpTimestamp.getColumnName(), Timestamp);
    }

    private void addArchive(
            String table,
            String id,
            long time,
            String field,
            ClpSchemaTreeNodeType type
    ) {
        db.addArchive(table, uuid(id), time, time);
        db.addColumn(table, field, type);
    }

    private static UUID uuid(String label) {
        return UUID.nameUUIDFromBytes(label.getBytes(UTF_8));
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
                Arrays.stream(expectedIds).map(id -> table + "/" + uuid(id)).collect(
                        toImmutableSet()
                ),
                ranges.toString()
        );
    }
}
