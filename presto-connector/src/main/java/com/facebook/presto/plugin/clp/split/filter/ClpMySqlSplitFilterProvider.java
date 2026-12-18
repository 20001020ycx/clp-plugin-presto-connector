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
package com.facebook.presto.plugin.clp.split.filter;

import static com.facebook.presto.plugin.clp.split.filter.ClpSplitFilterConfig.CustomSplitFilterOptions;
import static com.google.common.collect.ImmutableMap.toImmutableMap;
import static java.lang.String.format;

import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;

import com.facebook.airlift.log.Logger;
import com.fasterxml.jackson.annotation.JsonProperty;
import com.google.common.collect.ImmutableMap;
import com.google.inject.Inject;

import com.facebook.presto.plugin.clp.ClpConfig;

/**
 * Implementation for the CLP package's MySQL metadata database.
 */
public class ClpMySqlSplitFilterProvider extends ClpSplitFilterProvider {
    private static final Logger log = Logger.get(ClpMySqlSplitFilterProvider.class);

    @Inject
    public ClpMySqlSplitFilterProvider(ClpConfig config) {
        super(config);
        filterMap.forEach((scope, filters) -> {
            for (ClpSplitFilterConfig filter : filters) {
                if (!(filter.customOptions instanceof ClpMySqlCustomSplitFilterOptions)) {
                    continue;
                }
                ClpMySqlCustomSplitFilterOptions options
                        = (ClpMySqlCustomSplitFilterOptions)filter.customOptions;
                if (
                    options.rangeMapping != null && options.rangeMapping.isArchiveTimestampRange()
                ) {
                    log.warn(
                            "%s: Mapping '%s' to begin_timestamp and end_timestamp is deprecated. "
                                    + "Queries can miss rows if the bounds describe another field.",
                            scope,
                            filter.columnName
                    );
                }
            }
        });
    }

    /**
     * Performs regex-based replacements to rewrite {@code pushDownExpression} according to the
     * {@code "rangeMapping"} field in {@link ClpMySqlCustomSplitFilterOptions}. For example:
     * <ul>
     * <li>{@code "msg.timestamp" >= 1234} → {@code end_timestamp >= 1234}</li>
     * <li>{@code "msg.timestamp" <= 5678} → {@code begin_timestamp <= 5678}</li>
     * <li>{@code "msg.timestamp" = 4567} →
     * {@code (begin_timestamp <= 4567 AND end_timestamp >= 4567)}</li>
     * </ul>
     *
     * @param scope the filter's scope
     * @param pushDownExpression the expression to be rewritten
     * @return the rewritten expression
     */
    @Override
    public String remapSplitFilterPushDownExpression(String scope, String pushDownExpression) {
        String[] splitScope = scope.split("\\.");

        Map<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> mappings = new HashMap<>(
                getAllMappingsFromFilters(filterMap.get(splitScope[0]))
        );

        if (1 < splitScope.length) {
            mappings.putAll(
                    getAllMappingsFromFilters(filterMap.get(splitScope[0] + "." + splitScope[1]))
            );
        }

        if (3 == splitScope.length) {
            mappings.putAll(getAllMappingsFromFilters(filterMap.get(scope)));
        }

        String remappedSql = pushDownExpression;
        for (
            Map.Entry<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> entry : mappings
                    .entrySet()
        ) {
            String key = entry.getKey();
            ClpMySqlCustomSplitFilterOptions.RangeMapping value = entry.getValue();
            remappedSql = remappedSql.replaceAll(
                    format("\"(%s)\"\\s(>=?)\\s(-?[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)", key),
                    format("%s $2 $3", value.upperBound)
            );
            remappedSql = remappedSql.replaceAll(
                    format("\"(%s)\"\\s(<=?)\\s(-?[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)", key),
                    format("%s $2 $3", value.lowerBound)
            );
            remappedSql = remappedSql.replaceAll(
                    format("\"(%s)\"\\s(=)\\s(-?[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)", key),
                    format("(%s <= $3 AND %s >= $3)", value.lowerBound, value.upperBound)
            );
        }
        return remappedSql;
    }

    @Override
    protected Class<? extends CustomSplitFilterOptions> getCustomSplitFilterOptionsClass() {
        return ClpMySqlCustomSplitFilterOptions.class;
    }

    private Map<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> getAllMappingsFromFilters(
            List<ClpSplitFilterConfig> filters
    ) {
        return null != filters ? filters.stream().filter(
                filter -> filter.customOptions instanceof ClpMySqlCustomSplitFilterOptions
                        && ((ClpMySqlCustomSplitFilterOptions)filter.customOptions).rangeMapping
                                != null
        ).collect(
                toImmutableMap(
                        filter -> filter.columnName,
                        filter -> ((ClpMySqlCustomSplitFilterOptions)filter.customOptions).rangeMapping
                )
        ) : ImmutableMap.of();
    }

    /**
     * Custom options:
     * <ul>
     * <li><b>{@code rangeMapping}</b> <i>(optional)</i>: an object with the following properties:
     * <ul>
     * <li>{@code lowerBound}: The numeric metadata column that represents the lower bound
     * of values in a split for the numeric data column.</li>
     * <li>{@code upperBound}: The numeric metadata column that represents the upper bound
     * of values in a split for the numeric data column.</li>
     * </ul>
     * </li>
     * </ul>
     */
    protected static class ClpMySqlCustomSplitFilterOptions implements CustomSplitFilterOptions {
        @JsonProperty("rangeMapping")
        public RangeMapping rangeMapping;

        public static class RangeMapping {
            @JsonProperty("lowerBound")
            public String lowerBound;

            @JsonProperty("upperBound")
            public String upperBound;

            boolean isArchiveTimestampRange() {
                return matchesColumn(lowerBound, "begin_timestamp") && matchesColumn(
                        upperBound,
                        "end_timestamp"
                );
            }

            private static boolean matchesColumn(String bound, String column) {
                if (bound == null) { return false; }
                // The configured SQL identifier can include a table qualifier and quotes.
                String name = bound.substring(bound.lastIndexOf('.') + 1).trim();
                return column.equalsIgnoreCase(name) || ("`" + column + "`").equalsIgnoreCase(name)
                        || ("\"" + column + "\"").equalsIgnoreCase(name);
            }

            @Override
            public boolean equals(Object o) {
                if (this == o) { return true; }
                if (!(o instanceof RangeMapping)) { return false; }
                RangeMapping that = (RangeMapping)o;
                return Objects.equals(lowerBound, that.lowerBound) && Objects.equals(
                        upperBound,
                        that.upperBound
                );
            }

            @Override
            public int hashCode() {
                return Objects.hash(lowerBound, upperBound);
            }
        }
    }
}
