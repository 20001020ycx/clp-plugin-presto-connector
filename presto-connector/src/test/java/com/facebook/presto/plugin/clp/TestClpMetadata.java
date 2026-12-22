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

import static com.facebook.presto.common.type.BigintType.BIGINT;
import static com.facebook.presto.common.type.BooleanType.BOOLEAN;
import static com.facebook.presto.common.type.DoubleType.DOUBLE;
import static com.facebook.presto.common.type.VarcharType.VARCHAR;
import static com.facebook.presto.plugin.clp.ClpMetadata.DEFAULT_SCHEMA_NAME;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Boolean;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.ClpString;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Float;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.Integer;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.UnstructuredArray;
import static com.facebook.presto.plugin.clp.metadata.ClpSchemaTreeNodeType.VarString;
import static com.facebook.presto.testing.TestingConnectorSession.SESSION;
import static org.testng.Assert.assertEquals;
import static org.testng.Assert.assertThrows;

import java.util.HashSet;
import java.util.Optional;

import com.facebook.presto.common.type.ArrayType;
import com.facebook.presto.common.type.RowType;
import com.facebook.presto.spi.ColumnMetadata;
import com.facebook.presto.spi.ConnectorTableMetadata;
import com.facebook.presto.spi.PrestoException;
import com.facebook.presto.spi.SchemaTableName;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableSet;
import org.testng.annotations.AfterMethod;
import org.testng.annotations.BeforeMethod;
import org.testng.annotations.Test;

import com.facebook.presto.plugin.clp.metadata.ClpMetadataProvider;
import com.facebook.presto.plugin.clp.metadata.ClpMySqlMetadataProvider;
import com.facebook.presto.plugin.clp.mockdb.ClpMockMetadataDatabase;

@Test(singleThreaded = true)
public class TestClpMetadata {
    private static final String TABLE_NAME = "test_metadata";
    private ClpMockMetadataDatabase mockMetadataDatabase;
    private ClpMetadataProvider metadataProvider;
    private ClpMetadata metadata;

    @BeforeMethod
    public void setUp() {
        mockMetadataDatabase = new ClpMockMetadataDatabase();
        mockMetadataDatabase.addDataset(TABLE_NAME, "/archives/test_metadata");
        mockMetadataDatabase.addColumn(TABLE_NAME, "a", Integer);
        mockMetadataDatabase.addColumn(TABLE_NAME, "a", ClpString);
        mockMetadataDatabase.addColumn(TABLE_NAME, "b", Float);
        mockMetadataDatabase.addColumn(TABLE_NAME, "b", ClpString);
        mockMetadataDatabase.addColumn(TABLE_NAME, "c.d", Boolean);
        mockMetadataDatabase.addColumn(TABLE_NAME, "c.e", VarString);
        mockMetadataDatabase.addColumn(TABLE_NAME, "f.g.h", UnstructuredArray);
        ClpConfig config = mockMetadataDatabase.getConfig();
        metadataProvider = new ClpMySqlMetadataProvider(config);
        metadata = new ClpMetadata(config, metadataProvider);
    }

    @AfterMethod
    public void tearDown() {
        if (null != mockMetadataDatabase) {
            mockMetadataDatabase.close();
        }
    }

    @Test
    public void testListSchemaNames() {
        assertEquals(metadata.listSchemaNames(SESSION), ImmutableList.of(DEFAULT_SCHEMA_NAME));
    }

    @Test
    public void testIncompatibleSchemaDoesNotLookLikeAnEmptyCatalog() {
        mockMetadataDatabase.execute("ALTER TABLE test_datasets DROP COLUMN archive_storage_path");
        assertThrows(
                PrestoException.class,
                () -> metadataProvider.listTableHandles(DEFAULT_SCHEMA_NAME)
        );
    }

    @Test
    public void testListTables() {
        mockMetadataDatabase.addDataset("retired", "/archives/retired");
        mockMetadataDatabase.execute(
                "UPDATE test_datasets SET is_deleted = TRUE WHERE name = 'retired'"
        );
        ImmutableSet.Builder<SchemaTableName> builder = ImmutableSet.builder();
        builder.add(new SchemaTableName(DEFAULT_SCHEMA_NAME, TABLE_NAME));
        assertEquals(
                new HashSet<>(metadata.listTables(SESSION, Optional.empty())),
                builder.build()
        );
    }

    @Test
    public void testOriginalColumnWithTypeSuffixIsNotDeprecated() {
        ClpColumnHandle column = new ClpColumnHandle("status_bigint", BIGINT);
        assertEquals(column.getColumnMetadata().getComment(), Optional.empty());
    }

    @Test
    public void testAccessorSuggestionsQuoteFieldNames() {
        ClpColumnHandle flag = new ClpColumnHandle("it's_boolean", "it's", BOOLEAN);
        ClpColumnHandle array = new ClpColumnHandle("it's_array", "it's", new ArrayType(VARCHAR));
        assertEquals(
                flag.getColumnMetadata().getComment(),
                Optional.of("Deprecated. Use CLP_GET_BOOL('it''s').")
        );
        assertEquals(
                array.getColumnMetadata().getComment(),
                Optional.of("Deprecated. Use CLP_GET_STRING_ARRAY('it''s').")
        );
    }

    @Test
    public void testGetTableMetadata() {
        // A different dataset's type for the same path must not change this table's schema.
        mockMetadataDatabase.addDataset("other", "prefix/other");
        mockMetadataDatabase.addColumn("other", "a", Boolean);
        ClpTableHandle clpTableHandle = (ClpTableHandle)metadata.getTableHandle(
                SESSION,
                new SchemaTableName(DEFAULT_SCHEMA_NAME, TABLE_NAME)
        );
        assertEquals(clpTableHandle.getTablePath(), "/archives/test_metadata");
        ConnectorTableMetadata tableMetadata = metadata.getTableMetadata(SESSION, clpTableHandle);
        ImmutableSet<ColumnMetadata> columnMetadata = ImmutableSet.<ColumnMetadata>builder().add(
                ColumnMetadata.builder().setName("a_bigint").setType(BIGINT).setNullable(true)
                        .setComment("Deprecated. Use CLP_GET_BIGINT('a').").build()
        ).add(
                ColumnMetadata.builder().setName("a_varchar").setType(VARCHAR).setNullable(true)
                        .setComment("Deprecated. Use CLP_GET_STRING('a').").build()
        ).add(
                ColumnMetadata.builder().setName("b_double").setType(DOUBLE).setNullable(true)
                        .setComment("Deprecated. Use CLP_GET_DOUBLE('b').").build()
        ).add(
                ColumnMetadata.builder().setName("b_varchar").setType(VARCHAR).setNullable(true)
                        .setComment("Deprecated. Use CLP_GET_STRING('b').").build()
        ).add(
                ColumnMetadata.builder().setName("c").setType(
                        RowType.from(
                                ImmutableList.of(
                                        RowType.field("d", BOOLEAN),
                                        RowType.field("e", VARCHAR)
                                )
                        )
                ).setNullable(true).build()
        ).add(
                ColumnMetadata.builder().setName("f").setType(
                        RowType.from(
                                ImmutableList.of(
                                        RowType.field(
                                                "g",
                                                RowType.from(
                                                        ImmutableList.of(
                                                                RowType.field(
                                                                        "h",
                                                                        new ArrayType(VARCHAR)
                                                                )
                                                        )
                                                )
                                        )
                                )
                        )
                ).setNullable(true).build()
        ).build();
        assertEquals(columnMetadata, ImmutableSet.copyOf(tableMetadata.getColumns()));
    }
}
