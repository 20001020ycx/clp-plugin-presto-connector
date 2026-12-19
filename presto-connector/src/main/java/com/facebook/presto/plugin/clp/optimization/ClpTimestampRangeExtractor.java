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

import java.util.HashMap;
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

public final class ClpTimestampRangeExtractor {
    private ClpTimestampRangeExtractor() {}

    /**
     * Returns the time range every matching row must satisfy for each constrained field path.
     * A range may span gaps between alternatives, so it only narrows the archive scan.
     */
    public static Map<String, Range> extract(
            DomainTranslator domainTranslator,
            ConnectorSession session,
            RowExpression predicate,
            ClpFilterToKqlConverter converter
    ) {
        // Presto requires the extractor to accept Boolean variables used as predicates.
        Map<RowExpression, Domain> domains = domainTranslator.fromPredicate(
                session,
                predicate,
                (expression, domain) -> getColumnReference(expression)
        ).getTupleDomain().getDomains().orElse(ImmutableMap.of());

        // A column reference and a typed getter can resolve to the same field path.
        Map<String, Domain> timestampDomains = new HashMap<>();
        domains.forEach((expression, domain) -> {
            if (!TIMESTAMP.equals(domain.getType())) { return; }
            expression.accept(converter, null).getPushDownExpression().ifPresent(
                    path -> timestampDomains.merge(path, domain, Domain::intersect)
            );
        });

        ImmutableMap.Builder<String, Range> ranges = ImmutableMap.builder();
        timestampDomains.forEach((path, domain) -> {
            if (domain.isNullAllowed() || domain.getValues().isNone()) { return; }
            Range span = domain.getValues().getRanges().getSpan();
            if (!span.isAll()) {
                ranges.put(path, span);
            }
        });
        return ranges.build();
    }

    private static Optional<RowExpression> getColumnReference(RowExpression expression) {
        boolean isColumn = expression instanceof VariableReferenceExpression;
        boolean isNestedField = expression instanceof SpecialFormExpression && DEREFERENCE
                == ((SpecialFormExpression)expression).getForm();
        return isColumn || isNestedField ? Optional.of(expression) : Optional.empty();
    }
}
