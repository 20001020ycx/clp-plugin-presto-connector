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

import static com.facebook.presto.spi.session.PropertyMetadata.booleanProperty;
import static com.facebook.presto.spi.session.PropertyMetadata.longProperty;
import static java.util.Objects.requireNonNull;

import java.util.List;
import javax.inject.Inject;

import com.facebook.airlift.bootstrap.LifeCycleManager;
import com.facebook.airlift.log.Logger;
import com.facebook.presto.common.type.TypeManager;
import com.facebook.presto.spi.connector.Connector;
import com.facebook.presto.spi.connector.ConnectorCodecProvider;
import com.facebook.presto.spi.connector.ConnectorMetadata;
import com.facebook.presto.spi.connector.ConnectorPlanOptimizerProvider;
import com.facebook.presto.spi.connector.ConnectorRecordSetProvider;
import com.facebook.presto.spi.connector.ConnectorSplitManager;
import com.facebook.presto.spi.connector.ConnectorTransactionHandle;
import com.facebook.presto.spi.function.FunctionMetadataManager;
import com.facebook.presto.spi.function.StandardFunctionResolution;
import com.facebook.presto.spi.session.PropertyMetadata;
import com.facebook.presto.spi.transaction.IsolationLevel;

import com.facebook.presto.plugin.clp.codec.ClpConnectorCodecProvider;
import com.facebook.presto.plugin.clp.optimization.ClpPlanOptimizerProvider;
import com.facebook.presto.plugin.clp.split.filter.ClpSplitFilterProvider;

public class ClpConnector implements Connector {
    private static final Logger log = Logger.get(ClpConnector.class);

    private final LifeCycleManager lifeCycleManager;
    private final ClpMetadata metadata;
    private final ClpRecordSetProvider recordSetProvider;
    private final ClpSplitManager splitManager;
    private final FunctionMetadataManager functionManager;
    private final StandardFunctionResolution functionResolution;
    private final ClpSplitFilterProvider splitFilterProvider;
    private final TypeManager typeManager;

    @Inject
    public ClpConnector(
            LifeCycleManager lifeCycleManager,
            ClpMetadata metadata,
            ClpRecordSetProvider recordSetProvider,
            ClpSplitManager splitManager,
            FunctionMetadataManager functionManager,
            StandardFunctionResolution functionResolution,
            ClpSplitFilterProvider splitFilterProvider,
            TypeManager typeManager
    ) {
        this.lifeCycleManager = requireNonNull(lifeCycleManager, "lifeCycleManager is null");
        this.metadata = requireNonNull(metadata, "metadata is null");
        this.recordSetProvider = requireNonNull(recordSetProvider, "recordSetProvider is null");
        this.splitManager = requireNonNull(splitManager, "splitManager is null");
        this.functionManager = requireNonNull(functionManager, "functionManager is null");
        this.functionResolution = requireNonNull(functionResolution, "functionResolution is null");
        this.splitFilterProvider = requireNonNull(
                splitFilterProvider,
                "splitFilterProvider is null"
        );
        this.typeManager = requireNonNull(typeManager, "typeManager is null");
    }

    @Override
    public List<PropertyMetadata<?>> getSessionProperties() {
        return List.of(
                longProperty(
                        "decode_cache_bytes",
                        "Set this catalog's cache budget on participating workers, up to the configured maximum."
                                + " Requires cache management. Zero keeps the current budget",
                        0L,
                        false
                ),
                booleanProperty(
                        "decode_cache_clear",
                        "Clear this catalog's cache on participating workers before each statement scans."
                                + " Requires cache management",
                        false,
                        false
                ),
                booleanProperty(
                        "decode_cache_enabled",
                        "Read and populate the decoded-row cache for this session's statements",
                        true,
                        false
                ),
                booleanProperty(
                        "decode_cache_stats",
                        "Log this catalog's cache counters once per statement on participating workers."
                                + " Requires cache management",
                        false,
                        false
                )
        );
    }

    @Override
    public ConnectorPlanOptimizerProvider getConnectorPlanOptimizerProvider() {
        return new ClpPlanOptimizerProvider(
                functionManager,
                functionResolution,
                splitFilterProvider
        );
    }

    @Override
    public ConnectorTransactionHandle beginTransaction(
            IsolationLevel isolationLevel,
            boolean readOnly
    ) {
        return ClpTransactionHandle.INSTANCE;
    }

    @Override
    public ConnectorMetadata getMetadata(ConnectorTransactionHandle transactionHandle) {
        return metadata;
    }

    @Override
    public ConnectorRecordSetProvider getRecordSetProvider() { return recordSetProvider; }

    @Override
    public ConnectorSplitManager getSplitManager() { return splitManager; }

    @Override
    public ConnectorCodecProvider getConnectorCodecProvider() {
        return new ClpConnectorCodecProvider(typeManager);
    }

    @Override
    public final void shutdown() {
        try {
            lifeCycleManager.stop();
        } catch (Exception e) {
            log.error(e, "Error shutting down connector");
        }
    }
}
