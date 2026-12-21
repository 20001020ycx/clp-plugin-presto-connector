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

import static com.facebook.presto.plugin.clp.ClpErrorCode.CLP_UNSUPPORTED_SPLIT_SOURCE;
import static com.facebook.presto.plugin.clp.ClpSplit.SplitType.ARCHIVE;
import static java.lang.String.format;

import java.nio.ByteBuffer;
import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.SQLException;
import java.util.List;
import java.util.UUID;
import javax.inject.Inject;

import com.facebook.airlift.log.Logger;
import com.facebook.presto.spi.PrestoException;
import com.google.common.collect.ImmutableList;

import com.facebook.presto.plugin.clp.ClpConfig;
import com.facebook.presto.plugin.clp.ClpSplit;
import com.facebook.presto.plugin.clp.ClpTableHandle;
import com.facebook.presto.plugin.clp.ClpTableLayoutHandle;
import com.facebook.presto.plugin.clp.metadata.ClpMySqlSchema;

public class ClpMySqlSplitProvider implements ClpSplitProvider {
    // Column names
    public static final String ARCHIVES_TABLE_COLUMN_ID = "id";

    // Table suffixes
    public static final String ARCHIVES_TABLE_SUFFIX = "_archives";

    // SQL templates
    private static final String SQL_SELECT_ARCHIVES_TEMPLATE = format(
            "SELECT `%s` FROM `%%s%%s%s`",
            ARCHIVES_TABLE_COLUMN_ID,
            ARCHIVES_TABLE_SUFFIX
    );

    private static final String SQL_SELECT_SHARED_ARCHIVES_TEMPLATE
            = "SELECT a.uuid FROM `%1$sarchives` a"
                    + " JOIN `%1$sdatasets` d ON a.dataset_id = d.id"
                    + " WHERE d.name = ? AND d.is_deleted = FALSE";

    private static final Logger log = Logger.get(ClpMySqlSplitProvider.class);

    private final ClpConfig config;
    private final ClpMySqlSchema schema = new ClpMySqlSchema();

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
        String prefix = config.getMetadataTablePrefix();
        try (Connection connection = getConnection()) {
            boolean shared = schema.usesSharedTables(connection, prefix);
            String archivePathQuery = shared ? format(SQL_SELECT_SHARED_ARCHIVES_TEMPLATE, prefix)
                    : format(SQL_SELECT_ARCHIVES_TEMPLATE, prefix, tableName);
            log.debug("Query for archive: %s", archivePathQuery);
            try (PreparedStatement statement = connection.prepareStatement(archivePathQuery)) {
                if (shared) {
                    statement.setString(1, tableName);
                }
                try (ResultSet resultSet = statement.executeQuery()) {
                    while (resultSet.next()) {
                        String archiveId = shared ? readArchiveUuid(resultSet)
                                : resultSet.getString(ARCHIVES_TABLE_COLUMN_ID);
                        splits.add(
                                new ClpSplit(
                                        tablePath + "/" + archiveId,
                                        ARCHIVE,
                                        clpTableLayoutHandle.getKqlQuery()
                                )
                        );
                    }
                }
            }
        } catch (SQLException e) {
            throw new PrestoException(
                    CLP_UNSUPPORTED_SPLIT_SOURCE,
                    "Failed to list archives for dataset " + tableName,
                    e
            );
        }

        ImmutableList<ClpSplit> result = splits.build();
        log.debug("Number of splits: %s", result.size());
        return result;
    }

    // Shared tables use a numeric row ID, but the filename is still the UUID in text form.
    private static String readArchiveUuid(ResultSet resultSet) throws SQLException {
        ByteBuffer bytes = ByteBuffer.wrap(resultSet.getBytes("uuid"));
        return new UUID(bytes.getLong(), bytes.getLong()).toString();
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
