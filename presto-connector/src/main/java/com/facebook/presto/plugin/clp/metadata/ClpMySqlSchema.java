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

import java.sql.Connection;
import java.sql.ResultSet;
import java.sql.ResultSetMetaData;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.HashSet;
import java.util.Set;

import com.facebook.presto.spi.PrestoException;

/** Detects the catalog's metadata layout on the first lookup, even when no datasets exist. */
public final class ClpMySqlSchema {
    private Boolean shared;

    public synchronized boolean usesSharedTables(Connection connection, String prefix) {
        if (shared != null) { return shared; }

        // Table creation can leave the old datasets table alongside new, empty shared tables.
        // Inspect the datasets table itself rather than looking for the other tables by name.
        String query = format("SELECT * FROM `%sdatasets` WHERE 1 = 0", prefix);
        try (
                Statement statement = connection.createStatement();
                ResultSet rows = statement.executeQuery(query)
        ) {
            ResultSetMetaData metadata = rows.getMetaData();
            Set<String> columns = new HashSet<>();
            for (int i = 1; i <= metadata.getColumnCount(); i++) {
                columns.add(metadata.getColumnName(i));
            }
            if (columns.containsAll(Set.of("name", "id", "archive_storage_path", "is_deleted"))) {
                shared = true;
            } else if (columns.containsAll(Set.of("name", "archive_storage_directory"))) {
                shared = false;
            } else {
                throw new PrestoException(
                        CLP_UNSUPPORTED_METADATA_SOURCE,
                        format("Unrecognized schema for `%sdatasets`", prefix)
                );
            }
            return shared;
        } catch (SQLException e) {
            throw new PrestoException(
                    CLP_UNSUPPORTED_METADATA_SOURCE,
                    format("Cannot determine the schema of `%sdatasets`", prefix),
                    e
            );
        }
    }
}
