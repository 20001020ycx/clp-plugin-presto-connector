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
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertTrue;

import java.util.Map;

import com.facebook.presto.common.predicate.Range;
import com.facebook.presto.common.type.TimeZoneKey;
import com.facebook.presto.sql.relational.RowExpressionDomainTranslator;
import com.google.common.collect.ImmutableMap;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.optimization.ClpFilterToKqlConverter;
import com.facebook.presto.plugin.clp.optimization.ClpTimestampRangeExtractor;

@Test(singleThreaded = true)
public class TestClpTimestampArchiveSelection extends TestClpQueryBase {
    private static final long DAY = 86_400_000L;
    private static final long JAN_1 = 1672531200000L;
    private static final long JAN_2 = JAN_1 + DAY;
    private static final long JAN_3 = JAN_2 + DAY;
    private final SessionHolder sessionHolder = new SessionHolder(TimeZoneKey.UTC_KEY);
    private final RowExpressionDomainTranslator translator = new RowExpressionDomainTranslator(
            metadata
    );
    private final ClpFilterToKqlConverter converter = new ClpFilterToKqlConverter(
            standardFunctionResolution,
            functionAndTypeManager,
            variableToColumnHandleMap
    );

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

}
