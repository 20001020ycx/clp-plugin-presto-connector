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

import static com.google.common.base.MoreObjects.toStringHelper;

import java.util.Map;
import java.util.Objects;
import java.util.Optional;

import com.facebook.presto.common.predicate.Range;
import com.facebook.presto.spi.ConnectorTableLayoutHandle;
import com.fasterxml.jackson.annotation.JsonCreator;
import com.fasterxml.jackson.annotation.JsonProperty;
import com.google.common.collect.ImmutableMap;

public class ClpTableLayoutHandle implements ConnectorTableLayoutHandle {
    private final ClpTableHandle table;
    private final Optional<String> kqlQuery;

    // Split listing runs on the coordinator, so the ranges aren't serialized for workers.
    private final Map<String, Range> timestampRanges;

    @JsonCreator
    public ClpTableLayoutHandle(@JsonProperty("table")
    ClpTableHandle table, @JsonProperty("kqlQuery")
    Optional<String> kqlQuery) {
        this(table, kqlQuery, ImmutableMap.of());
    }

    /**
     * @param table the table to scan
     * @param kqlQuery the KQL that CLP evaluates on each record
     * @param timestampRanges the range of values a matching row must have at each timestamp
     * field, keyed by the field's path in the logs
     */
    public ClpTableLayoutHandle(
            ClpTableHandle table,
            Optional<String> kqlQuery,
            Map<String, Range> timestampRanges
    ) {
        this.table = table;
        this.kqlQuery = kqlQuery;
        this.timestampRanges = ImmutableMap.copyOf(timestampRanges);
    }

    @JsonProperty
    public ClpTableHandle getTable() { return table; }

    @JsonProperty
    public Optional<String> getKqlQuery() { return kqlQuery; }

    public Map<String, Range> getTimestampRanges() { return timestampRanges; }

    @Override
    public boolean equals(Object o) {
        if (this == o) { return true; }
        if (o == null || getClass() != o.getClass()) { return false; }
        ClpTableLayoutHandle that = (ClpTableLayoutHandle)o;
        return Objects.equals(table, that.table) && Objects.equals(kqlQuery, that.kqlQuery)
                && timestampRanges.equals(that.timestampRanges);
    }

    @Override
    public int hashCode() {
        return Objects.hash(table, kqlQuery, timestampRanges);
    }

    @Override
    public String toString() {
        return toStringHelper(this).add("table", table).add("kqlQuery", kqlQuery).add(
                "timestampRanges",
                timestampRanges
        ).toString();
    }
}
