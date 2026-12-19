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
package com.facebook.presto.plugin.clp.split;

import static com.facebook.presto.plugin.clp.ClpSplit.SplitType.ARCHIVE;
import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_COLUMN_NAME;
import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_COLUMN_TYPE;
import static com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider.COLUMN_METADATA_TABLE_SUFFIX;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Timestamp;
import static java.lang.String.format;
import static java.util.Collections.nCopies;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.SQLException;
import java.util.List;
import java.util.Map;
import java.util.StringJoiner;
import javax.inject.Inject;

import com.facebook.airlift.log.Logger;
import com.facebook.presto.common.predicate.Range;
import com.google.common.collect.ImmutableList;

import com.facebook.presto.plugin.clp.ClpConfig;
import com.facebook.presto.plugin.clp.ClpSplit;
import com.facebook.presto.plugin.clp.ClpTableHandle;
import com.facebook.presto.plugin.clp.ClpTableLayoutHandle;

public class ClpMySqlSplitProvider implements ClpSplitProvider {
    // Column names
    public static final String ARCHIVES_TABLE_COLUMN_ID = "id";
    public static final String ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP = "begin_timestamp";
    public static final String ARCHIVES_TABLE_COLUMN_END_TIMESTAMP = "end_timestamp";

    // Table suffixes
    public static final String ARCHIVES_TABLE_SUFFIX = "_archives";

    // SQL templates
    private static final String SQL_SELECT_ARCHIVES_TEMPLATE = format(
            "SELECT `%s` FROM `%%s%%s%s`",
            ARCHIVES_TABLE_COLUMN_ID,
            ARCHIVES_TABLE_SUFFIX
    );

    // clp-s reserves Timestamp for the timestamp key. A path can have several recorded types.
    private static final String SQL_SELECT_ELIGIBLE_TIMESTAMP_FIELDS_TEMPLATE = format(
            "SELECT `%s` FROM `%%s%%s%s` WHERE `%s` IN (%%s) GROUP BY `%s`"
                    + " HAVING MIN(`%s`) = %d AND MAX(`%s`) = %d",
            COLUMN_METADATA_TABLE_COLUMN_NAME,
            COLUMN_METADATA_TABLE_SUFFIX,
            COLUMN_METADATA_TABLE_COLUMN_NAME,
            COLUMN_METADATA_TABLE_COLUMN_NAME,
            COLUMN_METADATA_TABLE_COLUMN_TYPE,
            Timestamp.getType(),
            COLUMN_METADATA_TABLE_COLUMN_TYPE,
            Timestamp.getType()
    );

    private static final Logger log = Logger.get(ClpMySqlSplitProvider.class);

    private final ClpConfig config;

    @Inject
    public ClpMySqlSplitProvider(ClpConfig config) {
        try {
            Class.forName("com.mysql.cj.jdbc.Driver");
        } catch (ClassNotFoundException e) {
            log.error(e, "Failed to load MySQL JDBC driver");
            throw new RuntimeException("MySQL JDBC driver not found", e);
        }
        this.config = config;
    }

    @Override
    public List<ClpSplit> listSplits(ClpTableLayoutHandle clpTableLayoutHandle) {
        ImmutableList.Builder<ClpSplit> splits = new ImmutableList.Builder<>();
        ClpTableHandle clpTableHandle = clpTableLayoutHandle.getTable();
        String tablePath = clpTableHandle.getTablePath();
        String tableName = clpTableHandle.getSchemaTableName().getTableName();
        String archivePathQuery = format(
                SQL_SELECT_ARCHIVES_TEMPLATE,
                config.getMetadataTablePrefix(),
                tableName
        );

        try (Connection connection = getConnection()) {
            Map<String, Range> timestampRanges = clpTableLayoutHandle.getTimestampRanges();
            if (!timestampRanges.isEmpty()) {
                // A new archive could change which timestamp fields are eligible between reads.
                connection.setTransactionIsolation(Connection.TRANSACTION_REPEATABLE_READ);
                connection.setAutoCommit(false);
                archivePathQuery += getTimestampBoundsFilter(
                        connection,
                        tableName,
                        timestampRanges
                );
            }
            log.debug("Query for archive: %s", archivePathQuery);
            // Fetch archive IDs and create splits
            try (
                    PreparedStatement statement = connection.prepareStatement(archivePathQuery);
                    ResultSet resultSet = statement.executeQuery()
            ) {
                while (resultSet.next()) {
                    final String archiveId = resultSet.getString(ARCHIVES_TABLE_COLUMN_ID);
                    final String archivePath = tablePath + "/" + archiveId;
                    splits.add(
                            new ClpSplit(archivePath, ARCHIVE, clpTableLayoutHandle.getKqlQuery())
                    );
                }
            }
        } catch (SQLException e) {
            log.warn("Database error while processing splits for %s: %s", tableName, e);
        }

        ImmutableList<ClpSplit> result = splits.build();
        log.debug("Number of splits: %s", result.size());
        return result;
    }

    /**
     * A field is eligible for archive filtering if every archive containing it used it as the
     * timestamp key. Otherwise, its values may fall outside the archive bounds. An archive
     * missing the field can only cause an extra scan because the worker checks the field in KQL.
     */
    private String getTimestampBoundsFilter(
            Connection connection,
            String tableName,
            Map<String, Range> timestampRanges
    ) {
        String eligibleTimestampFieldsQuery = format(
                SQL_SELECT_ELIGIBLE_TIMESTAMP_FIELDS_TEMPLATE,
                config.getMetadataTablePrefix(),
                tableName,
                String.join(", ", nCopies(timestampRanges.size(), "?"))
        );
        StringJoiner overlaps = new StringJoiner(" AND ");
        try (
                PreparedStatement statement = connection.prepareStatement(
                        eligibleTimestampFieldsQuery
                )
        ) {
            int parameterIndex = 1;
            for (String path : timestampRanges.keySet()) {
                statement.setString(parameterIndex++, path);
            }
            try (ResultSet resultSet = statement.executeQuery()) {
                while (resultSet.next()) {
                    Range range = timestampRanges.get(
                            resultSet.getString(COLUMN_METADATA_TABLE_COLUMN_NAME)
                    );
                    if (null == range) {
                        continue;
                    }
                    if (!range.isLowUnbounded()) {
                        overlaps.add(
                                format(
                                        "`%s` %s %d",
                                        ARCHIVES_TABLE_COLUMN_END_TIMESTAMP,
                                        range.isLowInclusive() ? ">=" : ">",
                                        (long)range.getLowBoundedValue()
                                )
                        );
                    }
                    if (!range.isHighUnbounded()) {
                        overlaps.add(
                                format(
                                        "`%s` %s %d",
                                        ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP,
                                        range.isHighInclusive() ? "<=" : "<",
                                        (long)range.getHighBoundedValue()
                                )
                        );
                    }
                }
            }
        } catch (SQLException e) {
            log.warn(
                    "Listing all archives of %s; cannot determine eligible timestamp fields: %s",
                    tableName,
                    e
            );
            return "";
        }
        if (0 == overlaps.length()) { return ""; }

        // clp-s also writes [0, 0] when the archive has no timestamp key.
        return format(
                " WHERE (%s) OR (`%s` = 0 AND `%s` = 0)",
                overlaps,
                ARCHIVES_TABLE_COLUMN_BEGIN_TIMESTAMP,
                ARCHIVES_TABLE_COLUMN_END_TIMESTAMP
        );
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
}
