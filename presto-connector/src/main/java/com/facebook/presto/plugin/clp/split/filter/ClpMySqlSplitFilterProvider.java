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
import static com.google.common.collect.ImmutableList.toImmutableList;
import static com.google.common.collect.ImmutableMap.toImmutableMap;
import static java.lang.String.format;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.SQLException;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;
import java.util.regex.Pattern;

import com.facebook.airlift.log.Logger;
import com.fasterxml.jackson.annotation.JsonProperty;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableMap;
import com.google.common.collect.ImmutableSet;
import com.google.inject.Inject;

import com.facebook.presto.plugin.clp.ClpConfig;
import com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType;

/**
 * Implementation for the CLP package's MySQL metadata database.
 * <p>
 * </p>
 * Unless {@code clp.split-filter-timestamp-discovery-enabled} is {@code false}, the provider
 * discovers a range mapping onto the archive's {@code begin_timestamp} and {@code end_timestamp}
 * for every column whose only type in the dataset's {@code column_metadata} table is clp-s's
 * {@code Timestamp} type. The mapping is sound because:
 * <ul>
 * <li>clp-s gives the {@code Timestamp} type only to the field that an archive was compressed
 * with as its timestamp key, and an archive's {@code begin_timestamp} and {@code end_timestamp}
 * bound that field's values in epoch milliseconds.</li>
 * <li>If the column has no other type, every archive that holds a value of the column was
 * compressed with the column as its timestamp key, so its bounds cover the column. Any other
 * archive holds no value of the column, so a comparison on the column matches none of its
 * rows.</li>
 * <li>Archives compressed without a timestamp key have zero for both bounds. The discovered
 * mapping always keeps them, including one whose columns haven't been added to
 * {@code column_metadata} yet.</li>
 * </ul>
 * A column with more than one type (e.g., when one ingestion job used the field as its timestamp
 * key and another job didn't) gets no discovered mapping, since an archive might hold the column's
 * values under another type while its bounds cover a different field or nothing.
 * <p>
 * </p>
 * The argument relies on {@code column_metadata} listing the columns of every archive. CLP's
 * compression task adds an archive's columns right after registering the archive, and logs rather
 * than fails when that step fails. So until the columns are added, if ever, an archive compressed
 * with another timestamp key could hold the column under another type unnoticed.
 * <p>
 * </p>
 * Discovery reads {@code column_metadata} for each table scan, so a scan never uses an outdated
 * result. It doesn't apply to a table with a configured range mapping; whether the two agree is
 * logged.
 */
public class ClpMySqlSplitFilterProvider extends ClpSplitFilterProvider {
    private static final String SQL_SELECT_TIMESTAMP_COLUMN_TYPES_TEMPLATE = format(
            "SELECT `%1$s`, `%2$s` FROM `%%1$s%%2$s%3$s` WHERE `%1$s` IN "
                    + "(SELECT `%1$s` FROM `%%1$s%%2$s%3$s` WHERE `%2$s` = %4$d)",
            COLUMN_METADATA_TABLE_COLUMN_NAME,
            COLUMN_METADATA_TABLE_COLUMN_TYPE,
            COLUMN_METADATA_TABLE_SUFFIX,
            ClpSchemaTreeNodeType.Timestamp.getType()
    );

    private static final Logger log = Logger.get(ClpMySqlSplitFilterProvider.class);

    private final ClpConfig config;

    // The last discovery outcome logged for each table scope, so that each outcome is logged once.
    private final ConcurrentMap<String, String> loggedDiscoveryOutcomes = new ConcurrentHashMap<>();

    @Inject
    public ClpMySqlSplitFilterProvider(ClpConfig config) {
        super(config);
        this.config = config;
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
     * If a discovered filter rewrites the expression, the result also keeps archives whose
     * {@code begin_timestamp} and {@code end_timestamp} are both zero, since those archives have no
     * timestamp.
     *
     * @param scope the filter's scope
     * @param discoveredFilters the filters returned by {@link #discoverSplitFilters} for the table
     * being scanned
     * @param pushDownExpression the expression to be rewritten
     * @return the rewritten expression
     */
    @Override
    public String remapSplitFilterPushDownExpression(
            String scope,
            List<ClpSplitFilterConfig> discoveredFilters,
            String pushDownExpression
    ) {
        String remappedSql = remapRanges(pushDownExpression, getConfiguredMappings(scope));
        String sqlWithDiscoveredMappings = remapRanges(
                remappedSql,
                getAllMappingsFromFilters(discoveredFilters)
        );
        if (sqlWithDiscoveredMappings.equals(remappedSql)) { return remappedSql; }
        return format(
                "(%s) OR (%s = 0 AND %s = 0)",
                sqlWithDiscoveredMappings,
                ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP,
                ARCHIVES_TABLE_COLUMN_END_TIMESTAMP
        );
    }

    /**
     * Discovers a timestamp range mapping for each column that can soundly use one (see the class
     * documentation), unless discovery is disabled or the table has a configured range mapping. If
     * the metadata can't be read, no filter is discovered.
     *
     * @param tableScope the scope of the table, in the format {@code catalog.schema.table}
     * @return the discovered filters
     */
    @Override
    public List<ClpSplitFilterConfig> discoverSplitFilters(String tableScope) {
        if (!config.isSplitFilterTimestampDiscoveryEnabled()) { return ImmutableList.of(); }

        String tableName = tableScope.substring(tableScope.lastIndexOf('.') + 1);
        TimestampColumns timestampColumns = findTimestampColumns(tableName);
        Set<String> configuredColumns = getConfiguredMappings(tableScope).keySet();
        if (!configuredColumns.isEmpty()) {
            boolean isConflict = !configuredColumns.equals(timestampColumns.columnNames);
            logDiscoveryOutcomeOnce(
                    tableScope,
                    isConflict,
                    format(
                            "Using the configured range mappings for %s on %s, which %s the "
                                    + "discovered timestamp columns (%s)",
                            configuredColumns,
                            tableScope,
                            isConflict ? "differ from" : "match",
                            timestampColumns.description
                    )
            );
            return ImmutableList.of();
        }

        logDiscoveryOutcomeOnce(
                tableScope,
                timestampColumns.isReadFailure,
                format(
                        "Timestamp split filter discovery for %s: %s",
                        tableScope,
                        timestampColumns.description
                )
        );
        return timestampColumns.columnNames.stream().map(
                ClpMySqlSplitFilterProvider::createTimestampFilter
        ).collect(toImmutableList());
    }

    @Override
    protected Class<? extends CustomSplitFilterOptions> getCustomSplitFilterOptionsClass() {
        return ClpMySqlCustomSplitFilterOptions.class;
    }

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

    private static ClpSplitFilterConfig createTimestampFilter(String columnName) {
        ClpMySqlCustomSplitFilterOptions.RangeMapping rangeMapping
                = new ClpMySqlCustomSplitFilterOptions.RangeMapping();
        rangeMapping.lowerBound = ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP;
        rangeMapping.upperBound = ARCHIVES_TABLE_COLUMN_END_TIMESTAMP;
        ClpMySqlCustomSplitFilterOptions customOptions = new ClpMySqlCustomSplitFilterOptions();
        customOptions.rangeMapping = rangeMapping;

        ClpSplitFilterConfig filter = new ClpSplitFilterConfig();
        filter.columnName = columnName;
        filter.customOptions = customOptions;
        filter.required = false;
        return filter;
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

    /**
     * Reads the types of every column that has the {@code Timestamp} type in the table's
     * {@code column_metadata} table, and selects the columns that have no other type.
     *
     * @param tableName the name of the table
     * @return the selected columns, along with a description of the evidence for logging
     */
    private TimestampColumns findTimestampColumns(String tableName) {
        String query = format(
                SQL_SELECT_TIMESTAMP_COLUMN_TYPES_TEMPLATE,
                config.getMetadataTablePrefix(),
                tableName
        );
        Map<String, Set<Byte>> typesByColumn = new TreeMap<>();
        try (
                Connection connection = getConnection();
                PreparedStatement statement = connection.prepareStatement(query);
                ResultSet resultSet = statement.executeQuery()
        ) {
            while (resultSet.next()) {
                typesByColumn.computeIfAbsent(
                        resultSet.getString(COLUMN_METADATA_TABLE_COLUMN_NAME),
                        name -> new TreeSet<>()
                ).add(resultSet.getByte(COLUMN_METADATA_TABLE_COLUMN_TYPE));
            }
        } catch (SQLException e) {
            return new TimestampColumns(
                    ImmutableSet.of(),
                    "failed to read the column metadata: " + e.getMessage(),
                    true
            );
        }

        ImmutableSet.Builder<String> columnNames = ImmutableSet.builder();
        Map<String, Set<Byte>> mixedTypeColumns = new TreeMap<>();
        for (Map.Entry<String, Set<Byte>> entry : typesByColumn.entrySet()) {
            if (1 == entry.getValue().size()) {
                columnNames.add(entry.getKey());
            } else {
                mixedTypeColumns.put(entry.getKey(), entry.getValue());
            }
        }
        ImmutableSet<String> selectedColumnNames = columnNames.build();

        StringBuilder description = new StringBuilder();
        description.append(
                selectedColumnNames.isEmpty() ? "no column has only the Timestamp type"
                        : "columns with only the Timestamp type: " + selectedColumnNames
        );
        if (!mixedTypeColumns.isEmpty()) {
            description.append("; skipped columns that also have other types (type codes): ")
                    .append(mixedTypeColumns);
        }
        return new TimestampColumns(selectedColumnNames, description.toString(), false);
    }

    private void logDiscoveryOutcomeOnce(String tableScope, boolean isWarning, String message) {
        if (message.equals(loggedDiscoveryOutcomes.put(tableScope, message))) { return; }
        if (isWarning) {
            log.warn(message);
        } else {
            log.info(message);
        }
    }

    private Connection getConnection() throws SQLException {
        Connection connection = DriverManager.getConnection(
                config.getMetadataDbUrl(),
                config.getMetadataDbUser(),
                config.getMetadataDbPassword()
        );
        String dbName = config.getMetadataDbName();
        if (dbName != null && !dbName.isEmpty()) {
            connection.createStatement().execute(format("USE `%s`", dbName));
        }
        return connection;
    }

    private static final class TimestampColumns {
        private final ImmutableSet<String> columnNames;
        private final String description;
        private final boolean isReadFailure;

        private TimestampColumns(
                ImmutableSet<String> columnNames,
                String description,
                boolean isReadFailure
        ) {
            this.columnNames = columnNames;
            this.description = description;
            this.isReadFailure = isReadFailure;
        }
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
