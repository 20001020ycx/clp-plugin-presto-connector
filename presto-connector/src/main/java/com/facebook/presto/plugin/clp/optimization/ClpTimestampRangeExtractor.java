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
package com.facebook.presto.plugin.clp.optimization;

import static com.facebook.presto.common.type.TimestampType.TIMESTAMP;
import static com.facebook.presto.spi.relation.SpecialFormExpression.Form.DEREFERENCE;

import java.util.Map;
import java.util.Optional;

import com.facebook.presto.common.predicate.Domain;
import com.facebook.presto.common.predicate.Range;
import com.facebook.presto.spi.ConnectorSession;
import com.facebook.presto.spi.relation.DomainTranslator;
import com.facebook.presto.spi.relation.RowExpression;
import com.facebook.presto.spi.relation.SpecialFormExpression;
import com.facebook.presto.spi.relation.VariableReferenceExpression;
import com.google.common.collect.ImmutableMap;

/**
 * Finds the time range that a predicate requires of each timestamp field, so that split listing
 * can skip archives outside it.
 */
public final class ClpTimestampRangeExtractor {
    private ClpTimestampRangeExtractor() {}

    /**
     * @param domainTranslator Presto's translator from predicates to value domains
     * @param session the session planning the query
     * @param predicate the filter above the table scan
     * @param converter resolves a column reference to the field's path in the logs
     * @return for each timestamp field that every matching row must have, the smallest single
     * range containing all of its matching values, keyed by the field's path
     */
    public static Map<String, Range> extract(
            DomainTranslator domainTranslator,
            ConnectorSession session,
            RowExpression predicate,
            ClpFilterToKqlConverter converter
    ) {
        // Presto derives what every matching row must satisfy, so a negation or a disjunction
        // with an unrelated condition yields no range instead of an inverted or partial one.
        Map<String, Domain> domains = domainTranslator.fromPredicate(
                session,
                predicate,
                (expression, domain) -> getTimestampPath(expression, converter)
        ).getTupleDomain().getDomains().orElse(ImmutableMap.of());

        ImmutableMap.Builder<String, Range> ranges = ImmutableMap.builder();
        domains.forEach((path, domain) -> {
            if (domain.isNullAllowed() || domain.getValues().isNone()) { return; }
            Range span = domain.getValues().getRanges().getSpan();
            if (!span.isAll()) {
                ranges.put(path, span);
            }
        });
        return ranges.build();
    }

    private static Optional<String> getTimestampPath(
            RowExpression expression,
            ClpFilterToKqlConverter converter
    ) {
        // The archive bounds are timestamps. CLP_GET_BIGINT('ts') reads integers stored at the
        // same path, and those have no relation to the bounds.
        if (!TIMESTAMP.equals(expression.getType())) { return Optional.empty(); }
        boolean isColumn = expression instanceof VariableReferenceExpression;
        boolean isNestedField = expression instanceof SpecialFormExpression && DEREFERENCE
                == ((SpecialFormExpression)expression).getForm();
        if (!isColumn && !isNestedField) { return Optional.empty(); }
        return expression.accept(converter, null).getPushDownExpression();
    }
}
