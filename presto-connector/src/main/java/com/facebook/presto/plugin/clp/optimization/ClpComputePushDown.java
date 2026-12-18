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

import static com.facebook.presto.spi.ConnectorPlanRewriter.rewriteWith;
import static java.util.Objects.requireNonNull;

import java.util.Map;
import java.util.Optional;

import com.facebook.airlift.log.Logger;
import com.facebook.presto.spi.ColumnHandle;
import com.facebook.presto.spi.ConnectorPlanOptimizer;
import com.facebook.presto.spi.ConnectorPlanRewriter;
import com.facebook.presto.spi.ConnectorSession;
import com.facebook.presto.spi.TableHandle;
import com.facebook.presto.spi.VariableAllocator;
import com.facebook.presto.spi.function.FunctionMetadataManager;
import com.facebook.presto.spi.function.StandardFunctionResolution;
import com.facebook.presto.spi.plan.FilterNode;
import com.facebook.presto.spi.plan.PlanNode;
import com.facebook.presto.spi.plan.PlanNodeIdAllocator;
import com.facebook.presto.spi.plan.TableScanNode;
import com.facebook.presto.spi.relation.DomainTranslator;
import com.facebook.presto.spi.relation.RowExpression;
import com.facebook.presto.spi.relation.VariableReferenceExpression;

import com.facebook.presto.plugin.clp.ClpExpression;
import com.facebook.presto.plugin.clp.ClpTableHandle;
import com.facebook.presto.plugin.clp.ClpTableLayoutHandle;

public class ClpComputePushDown implements ConnectorPlanOptimizer {
    private static final Logger log = Logger.get(ClpComputePushDown.class);
    private final FunctionMetadataManager functionManager;
    private final StandardFunctionResolution functionResolution;
    private final DomainTranslator domainTranslator;

    public ClpComputePushDown(
            FunctionMetadataManager functionManager,
            StandardFunctionResolution functionResolution,
            DomainTranslator domainTranslator
    ) {
        this.functionManager = requireNonNull(functionManager, "functionManager is null");
        this.functionResolution = requireNonNull(functionResolution, "functionResolution is null");
        this.domainTranslator = requireNonNull(domainTranslator, "domainTranslator is null");
    }

    @Override
    public PlanNode optimize(
            PlanNode maxSubplan,
            ConnectorSession session,
            VariableAllocator variableAllocator,
            PlanNodeIdAllocator idAllocator
    ) {
        return rewriteWith(new Rewriter(idAllocator, session), maxSubplan);
    }

    private class Rewriter extends ConnectorPlanRewriter<Void> {
        private final PlanNodeIdAllocator idAllocator;
        private final ConnectorSession session;

        public Rewriter(PlanNodeIdAllocator idAllocator, ConnectorSession session) {
            this.idAllocator = idAllocator;
            this.session = session;
        }

        @Override
        public PlanNode visitFilter(FilterNode node, RewriteContext<Void> context) {
            if (!(node.getSource() instanceof TableScanNode)) { return node; }

            return processFilter(node, (TableScanNode)node.getSource());
        }

        private PlanNode processFilter(FilterNode filterNode, TableScanNode tableScanNode) {
            TableHandle tableHandle = tableScanNode.getTable();
            ClpTableHandle clpTableHandle = (ClpTableHandle)tableHandle.getConnectorHandle();

            Map<VariableReferenceExpression, ColumnHandle> assignments = tableScanNode
                    .getAssignments();

            ClpFilterToKqlConverter converter = new ClpFilterToKqlConverter(
                    functionResolution,
                    functionManager,
                    assignments
            );
            ClpExpression clpExpression = filterNode.getPredicate().accept(converter, null);
            Optional<String> kqlQuery = clpExpression.getPushDownExpression();
            Optional<RowExpression> remainingPredicate = clpExpression.getRemainingExpression();

            if (kqlQuery.isPresent()) {
                log.debug("KQL query: %s", kqlQuery.get());

                ClpTableLayoutHandle layoutHandle = new ClpTableLayoutHandle(
                        clpTableHandle,
                        kqlQuery,
                        Optional.empty(),
                        ClpTimestampRangeExtractor.extract(
                                domainTranslator,
                                session,
                                filterNode.getPredicate(),
                                converter
                        )
                );
                TableHandle newTableHandle = new TableHandle(
                        tableHandle.getConnectorId(),
                        clpTableHandle,
                        tableHandle.getTransaction(),
                        Optional.of(layoutHandle)
                );

                tableScanNode = new TableScanNode(
                        tableScanNode.getSourceLocation(),
                        idAllocator.getNextId(),
                        newTableHandle,
                        tableScanNode.getOutputVariables(),
                        tableScanNode.getAssignments(),
                        tableScanNode.getTableConstraints(),
                        tableScanNode.getCurrentConstraint(),
                        tableScanNode.getEnforcedConstraint(),
                        tableScanNode.getCteMaterializationInfo()
                );
            }

            if (remainingPredicate.isPresent()) {
                // Not all predicate pushed down, need new FilterNode
                return new FilterNode(
                        filterNode.getSourceLocation(),
                        idAllocator.getNextId(),
                        tableScanNode,
                        remainingPredicate.get()
                );
            } else {
                return tableScanNode;
            }
        }
    }
}
