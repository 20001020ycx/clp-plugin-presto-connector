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

import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_COLUMN_NAME;
import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_COLUMN_TYPE;
import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_SUFFIX;
import static com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider.ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP;
import static com.facebook.presto.plugin.clp.split.ClpMySqlSplitProvider.ARCHIVES_TABLE_COLUMN_END_TIMESTAMP;
import static com.facebook.presto.plugin.clp.split.filter.ClpSplitFilterConfig.CustomSplitFilterOptions;
import static com.google.common.collect.ImmutableMap.toImmutableMap;
import static java.lang.String.format;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.SQLException;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.regex.Pattern;

import com.facebook.airlift.log.Logger;
import com.fasterxml.jackson.annotation.JsonProperty;
import com.google.common.collect.ImmutableMap;
import com.google.common.collect.ImmutableSet;
import com.google.inject.Inject;

import com.facebook.presto.plugin.clp.ClpConfig;
import com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType;

/**
 * clp-s stores only an archive's timestamp key as {@code Timestamp}. If a field also has another
 * type, some archives may store it as ordinary data while their bounds describe a different field.
 * Discovery therefore relies on {@code column_metadata} covering every archive in the dataset.
 */
public class ClpMySqlSplitFilterProvider extends ClpSplitFilterProvider {
    private static final String SQL_SELECT_TIMESTAMP_COLUMNS = format(
            "SELECT `%1$s` FROM `%%s%%s%3$s` GROUP BY `%1$s` "
                    + "HAVING MIN(`%2$s`) = %4$d AND MAX(`%2$s`) = %4$d",
            COLUMN_METADATA_TABLE_COLUMN_NAME,
            COLUMN_METADATA_TABLE_COLUMN_TYPE,
            COLUMN_METADATA_TABLE_SUFFIX,
            ClpSchemaTreeNodeType.Timestamp.getType()
    );

    private static final Logger log = Logger.get(ClpMySqlSplitFilterProvider.class);

    private final ClpConfig config;
    private final Set<String> failedLookups = ConcurrentHashMap.newKeySet();

    @Inject
    public ClpMySqlSplitFilterProvider(ClpConfig config) {
        super(config);
        this.config = config;
    }

    @Override
    public Set<String> getColumnNames(String scope) {
        // A configured timestamp key may have changed. Only discovery can authorize using the
        // archive bounds, even when the column is required or the metadata lookup fails.
        Set<String> columns = new HashSet<>(super.getColumnNames(scope));
        getConfiguredMappings(scope).forEach((column, mapping) -> {
            if (mapping.isArchiveTimestampRange()) {
                columns.remove(column);
            }
        });
        return columns;
    }

    @Override
    public Set<String> discoverTimestampColumns(String tableScope) {
        // Tables with custom range mappings use their own metadata schema.
        for (
            ClpMySqlCustomSplitFilterOptions.RangeMapping mapping : getConfiguredMappings(
                    tableScope
            ).values()
        ) {
            if (!mapping.isArchiveTimestampRange()) { return ImmutableSet.of(); }
        }
        String tableName = tableScope.substring(tableScope.lastIndexOf('.') + 1);
        try {
            Set<String> columns = findTimestampColumns(tableName);
            failedLookups.remove(tableScope);
            return columns;
        } catch (SQLException e) {
            if (failedLookups.add(tableScope)) {
                log.warn(
                        "Cannot discover timestamp columns for %s: %s",
                        tableScope,
                        e.getMessage()
                );
            }
            return ImmutableSet.of();
        }
    }

    @Override
    public String remapSplitFilterPushDownExpression(
            String scope,
            Set<String> discoveredColumns,
            String pushDownExpression
    ) {
        if (discoveredColumns.isEmpty()) {
            Map<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> mappings
                    = getConfiguredMappings(scope);
            mappings.values().removeIf(
                    ClpMySqlCustomSplitFilterOptions.RangeMapping::isArchiveTimestampRange
            );
            return remapRanges(pushDownExpression, mappings);
        }

        Map<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> mappings = new HashMap<>();
        ClpMySqlCustomSplitFilterOptions.RangeMapping bounds
                = new ClpMySqlCustomSplitFilterOptions.RangeMapping();
        bounds.lowerBound = ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP;
        bounds.upperBound = ARCHIVES_TABLE_COLUMN_END_TIMESTAMP;
        for (String column : discoveredColumns) {
            mappings.put(column, bounds);
        }
        String sql = remapRanges(pushDownExpression, mappings);
        if (sql.equals(pushDownExpression)) { return sql; }

        // clp-s writes two zero bounds when it has no timestamp entry.
        return format("(%s) OR (%s = 0 AND %s = 0)", sql, bounds.lowerBound, bounds.upperBound);
    }

    @Override
    protected Class<? extends CustomSplitFilterOptions> getCustomSplitFilterOptionsClass() {
        return ClpMySqlCustomSplitFilterOptions.class;
    }

    // Archive bounds are inclusive: for example, ts >= x can match if end_timestamp >= x.
    private static String remapRanges(
            String pushDownExpression,
            Map<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> mappings
    ) {
        String remappedSql = pushDownExpression;
        for (
            Map.Entry<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> entry : mappings
                    .entrySet()
        ) {
            String key = Pattern.quote(entry.getKey());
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

    private Map<String, ClpMySqlCustomSplitFilterOptions.RangeMapping> getConfiguredMappings(
            String scope
    ) {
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
        return mappings;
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

    private Set<String> findTimestampColumns(String tableName) throws SQLException {
        String query = format(
                SQL_SELECT_TIMESTAMP_COLUMNS,
                config.getMetadataTablePrefix(),
                tableName
        );
        ImmutableSet.Builder<String> columns = ImmutableSet.builder();
        try (
                Connection connection = DriverManager.getConnection(
                        config.getMetadataDbUrl(),
                        config.getMetadataDbUser(),
                        config.getMetadataDbPassword()
                )
        ) {
            String dbName = config.getMetadataDbName();
            if (dbName != null && !dbName.isEmpty()) {
                connection.setCatalog(dbName);
            }
            try (
                    PreparedStatement statement = connection.prepareStatement(query);
                    ResultSet resultSet = statement.executeQuery()
            ) {
                while (resultSet.next()) {
                    columns.add(resultSet.getString(COLUMN_METADATA_TABLE_COLUMN_NAME));
                }
            }
        }
        return columns.build();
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
