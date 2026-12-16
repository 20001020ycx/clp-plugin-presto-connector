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
import static com.facebook.presto.common.type.TimestampType.TIMESTAMP;
import static com.facebook.presto.common.type.VarcharType.VARCHAR;
import static com.google.common.base.MoreObjects.toStringHelper;
import static java.lang.String.format;

import java.util.Map;
import java.util.Objects;

import com.facebook.presto.common.type.ArrayType;
import com.facebook.presto.common.type.Type;
import com.facebook.presto.spi.ColumnHandle;
import com.facebook.presto.spi.ColumnMetadata;
import com.fasterxml.jackson.annotation.JsonCreator;
import com.fasterxml.jackson.annotation.JsonProperty;
import com.google.common.collect.ImmutableMap;

public class ClpColumnHandle implements ColumnHandle {
    private static final Map<Type, String> FIELD_ACCESSORS = ImmutableMap.of(
            BIGINT,
            "CLP_GET_BIGINT",
            BOOLEAN,
            "CLP_GET_BOOL",
            DOUBLE,
            "CLP_GET_DOUBLE",
            VARCHAR,
            "CLP_GET_STRING",
            TIMESTAMP,
            "CLP_GET_TIMESTAMP",
            new ArrayType(VARCHAR),
            "CLP_GET_STRING_ARRAY"
    );

    private final String columnName;
    private final String originalColumnName;
    private final Type columnType;

    @JsonCreator
    public ClpColumnHandle(@JsonProperty("columnName")
    String columnName, @JsonProperty("originalColumnName")
    String originalColumnName, @JsonProperty("columnType")
    Type columnType) {
        this.columnName = columnName;
        this.originalColumnName = originalColumnName;
        this.columnType = columnType;
    }

    public ClpColumnHandle(String columnName, Type columnType) {
        this(columnName, columnName, columnType);
    }

    @JsonProperty
    public String getColumnName() { return columnName; }

    @JsonProperty
    public String getOriginalColumnName() { return originalColumnName; }

    @JsonProperty
    public Type getColumnType() { return columnType; }

    public ColumnMetadata getColumnMetadata() {
        ColumnMetadata.Builder builder = ColumnMetadata.builder().setName(columnName).setType(
                columnType
        );
        if (originalColumnName == null || columnName.equals(originalColumnName)) {
            return builder.build();
        }

        String accessor = FIELD_ACCESSORS.get(columnType);
        if (accessor != null) {
            String path = originalColumnName.replace("'", "''");
            builder.setComment(format("Deprecated. Use %s('%s').", accessor, path));
        }
        return builder.build();
    }

    @Override
    public int hashCode() {
        return Objects.hash(columnName, originalColumnName, columnType);
    }

    @Override
    public boolean equals(Object obj) {
        if (this == obj) { return true; }
        if (obj == null || getClass() != obj.getClass()) { return false; }
        ClpColumnHandle other = (ClpColumnHandle)obj;
        return Objects.equals(this.columnName, other.columnName) && Objects.equals(
                this.originalColumnName,
                other.originalColumnName
        ) && Objects.equals(this.columnType, other.columnType);
    }

    @Override
    public String toString() {
        return toStringHelper(this).add("columnName", columnName).add(
                "originalColumnName",
                originalColumnName
        ).add("columnType", columnType).toString();
    }
}
