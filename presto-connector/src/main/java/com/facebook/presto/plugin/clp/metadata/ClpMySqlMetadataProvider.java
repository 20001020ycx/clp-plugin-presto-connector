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
package com.facebook.presto.plugin.clp.metadata;

import static com.facebook.presto.plugin.clp.ClpErrorCode.CLP_UNSUPPORTED_METADATA_SOURCE;
import static java.lang.String.format;
import static java.nio.charset.StandardCharsets.UTF_8;

import java.sql.Connection;
import java.sql.DriverManager;
import java.sql.PreparedStatement;
import java.sql.ResultSet;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.List;
import javax.inject.Inject;

import com.facebook.airlift.log.Logger;
import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import com.google.common.collect.ImmutableList;

import com.facebook.presto.plugin.clp.ClpColumnHandle;
import com.facebook.presto.plugin.clp.ClpConfig;
import com.facebook.presto.plugin.clp.ClpTableHandle;

public class ClpMySqlMetadataProvider implements ClpMetadataProvider {
    private static final String SQL_SELECT_DATASETS = "SELECT name, archive_storage_path"
            + " FROM `%sdatasets` WHERE is_deleted = FALSE";
    private static final String SQL_SELECT_COLUMNS = "SELECT c.name, c.type"
            + " FROM `%1$scolumn_metadata` c JOIN `%1$sdatasets` d ON d.id = c.dataset_id"
            + " WHERE d.name = ? AND d.is_deleted = FALSE";

    private static final Logger log = Logger.get(ClpMySqlMetadataProvider.class);

    private final ClpConfig config;

    @Inject
    public ClpMySqlMetadataProvider(ClpConfig config) {
        try {
            Class.forName("com.mysql.cj.jdbc.Driver");
        } catch (ClassNotFoundException e) {
            log.error(e, "Failed to load MySQL JDBC driver");
            throw new RuntimeException("MySQL JDBC driver not found", e);
        }
        this.config = config;
    }

    @Override
    public List<ClpColumnHandle> listColumnHandles(SchemaTableName schemaTableName) {
        String prefix = config.getMetadataTablePrefix();
        String tableName = schemaTableName.getTableName();
        ClpSchemaTree schemaTree = new ClpSchemaTree(config.isPolymorphicTypeEnabled());
        try (
                Connection connection = getConnection();
                PreparedStatement statement = connection.prepareStatement(
                        format(SQL_SELECT_COLUMNS, prefix)
                )
        ) {
            statement.setString(1, tableName);
            try (ResultSet rows = statement.executeQuery()) {
                while (rows.next()) {
                    String name = new String(rows.getBytes("name"), UTF_8);
                    schemaTree.addColumn(name, rows.getByte("type"));
                }
            }
        } catch (SQLException e) {
            throw new PrestoException(
                    CLP_UNSUPPORTED_METADATA_SOURCE,
                    "Failed to load columns for dataset " + tableName,
                    e
            );
        }
        return schemaTree.collectColumnHandles();
    }

    @Override
    public List<ClpTableHandle> listTableHandles(String schemaName) {
        ImmutableList.Builder<ClpTableHandle> tableHandles = new ImmutableList.Builder<>();
        String prefix = config.getMetadataTablePrefix();
        try (
                Connection connection = getConnection();
                Statement statement = connection.createStatement();
                ResultSet resultSet = statement.executeQuery(format(SQL_SELECT_DATASETS, prefix))
        ) {
            while (resultSet.next()) {
                String tableName = resultSet.getString("name");
                String archiveStoragePath = resultSet.getString("archive_storage_path");
                if (
                    isValidIdentifier(tableName) && archiveStoragePath != null
                            && !archiveStoragePath.isEmpty()
                ) {
                    tableHandles.add(
                            new ClpTableHandle(
                                    new SchemaTableName(schemaName, tableName),
                                    archiveStoragePath
                            )
                    );
                } else {
                    log.warn("Ignoring invalid table name found in metadata: %s", tableName);
                }
            }
        } catch (SQLException e) {
            throw new PrestoException(
                    CLP_UNSUPPORTED_METADATA_SOURCE,
                    "Failed to list datasets from shared CLP metadata tables",
                    e
            );
        }
        return tableHandles.build();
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

    private boolean isValidIdentifier(String identifier) {
        return identifier != null && ClpConfig.SAFE_SQL_TABLE_NAME_PATTERN.matcher(identifier)
                .matches();
    }
}
