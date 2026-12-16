# Presto CLP coordinator connector plugin

## Requirements

* JDK 17
* [Task] >= 3.49.1

## Building

```shell
task presto-connector:build
```

## Testing

```shell
task presto-connector:test
```

That task runs the coordinator's unit tests, which cover it in isolation: SQL-to-KQL conversion,
plan rewriting, codec round-trips, and metadata and split listing against a mock database. For both
sides running together, see [integration-tests/README.md](../integration-tests/README.md).

## Providers

The connector always reads CLP archives the same way; what varies is where it learns *what exists
and where*. Two independent extension points cover that:

| Extension point | Answers | Selected by |
| --- | --- | --- |
| `ClpMetadataProvider` | which tables and columns exist | `clp.metadata-provider-type` |
| `ClpSplitProvider` | which archives a query must read | `clp.split-provider-type` |

Both default to `MYSQL`, backed by CLP's own metadata database, and are selected separately, so a
catalog may pair any metadata provider with any split provider. `INTEGRATION_TEST` serves both from
a directory of archives named by `clp.integration-test-archive-dir`, which is how the connector is
exercised without a metadata database.

### Timestamp split filters

By default, the `MYSQL` split filter provider discovers timestamp keys from the dataset's
`column_metadata` table. For `TIMESTAMP` comparisons, it can skip archives outside the query's time
range if the field's only recorded type is `Timestamp`. If the field also appears as an integer, for
example, some archives' bounds may describe a different field.

Discovered filters keep archives with two zero bounds because CLP also writes zeros when there's no
timestamp. An explicit `rangeMapping` in the file specified by `clp.split-filter-config` takes
precedence for the entire table and uses the bounds as written.

Discovery assumes all archives have been indexed. If column metadata can be incomplete, set
`clp.split-filter-timestamp-discovery-enabled=false` in the coordinator catalog.

[Task]: https://taskfile.dev
