# Presto CLP Velox connector plugin

## Requirements

* [Task] >= 3.49.1
* One of the following build environments:
  * A machine with:
    * CMake >= 3.28.3 and < 4.0
    * A C++20 compiler
    * The following libraries:
      * `libcurl4-openssl-dev`
      * `libevent-dev`
      * `libssl-dev`
  * A container with Velox's [dependencies][velox-deps-setup] installed, such as Presto's dev
    container ([prestodb/presto-native-dependency][presto-native-dependency]):
    * NOTE: Due to a bug in the container's GCC 12, log-surgeon won't compile; Instead, set
      `CC`/`CXX` to point at GCC 11 before building:

      ```shell
      export CC="gcc"
      export CXX="g++"
      ```

## Building

```shell
task velox-connector:build
```

Or with CMake directly:

```shell
task velox-connector:deps:install-all
cmake -S velox-connector -B build/velox-connector
cmake --build build/velox-connector -j
```

The built plugin will be at `build/velox-connector/libclp-plugin-velox-connector.so`.

## Decoded split cache

The native worker stores fully scanned archive and IR splits as checksummed, LZ4-compressed
Presto pages. Repeating a scan with the same catalog, split, KQL predicate and projected fields
replays the pages. The cache checks the identity of regular local files on lookup. Directory
archives bypass the cache because their members can change independently. Enable S3 caching
only for immutable objects, whose resolved endpoint, bucket and path identify the split.
Workers discard incomplete or oversized captures and decode missing or damaged entries again.

Configure the cache in the **worker** catalog file. Workers running as the same OS account can
share a cache root on a filesystem supporting advisory locks and atomic rename. Each catalog
uses a private subdirectory named from its connector ID. Entries, capacity, eviction, and clear
operations are scoped to that subdirectory.

| Worker property | Default | Purpose |
| --- | --- | --- |
| `clp.decode-cache-enabled` | `true` for FS, `false` for S3 | Enable cache reads and writes |
| `clp.decode-cache-dir` | `$TMPDIR/clp_decode_cache` (under `/tmp` if unset) | Root directory for per-catalog caches |
| `clp.decode-cache` | 536870912 bytes (512 MiB) | Initial and maximum disk budget per catalog |
| `clp.decode-cache-entry-bytes` | 4194304 bytes (4 MiB) | Maximum serialized entry size and maximum estimated flat size of a page eligible for capture |
| `clp.decode-cache-max-entries` | 65536 | Maximum number of published entries |
| `clp.decode-cache-management-enabled` | `false` | Allow resize, clear and worker-log requests for the catalog |
| `clp.decode-cache-concurrent-captures` | 16 | Maximum simultaneous captures per catalog per worker (1–64) |

A zero byte budget, entry size or entry count disables caching. Workers persist runtime
capacity changes in the catalog directory. When a limit is reached, they evict least-recently-used
entries in batches. Provision custom cache roots so only trusted workers can write to them.

To allow runtime management, an administrator must enable `clp.decode-cache-management-enabled`
on the catalog's workers. Use Presto session-property access control to restrict which users can
set the three management properties. Session bypass is available independently.

| Catalog session property | Default | Effect on a worker scanning the catalog |
| --- | --- | --- |
| `decode_cache_bytes` | `0` | A positive value up to the configured `clp.decode-cache` changes the persistent catalog budget. Zero keeps its current value. |
| `decode_cache_clear` | `false` | Clear entries before the statement scans. Reset after the desired statement. |
| `decode_cache_enabled` | `true` | Set to false to bypass reads and writes. Combine with clear to leave the cache empty. |
| `decode_cache_stats` | `false` | Log a worker snapshot containing disk hits, misses, inserts, evictions, skips and aborted captures. |

For example, `SET SESSION clp.decode_cache_enabled = false` bypasses the cache for the
`clp` catalog until reset. Per-scan counters appear in query runtime statistics under
`clp.decodeCache.hits`, `misses`, `inserts` and `abortedCaptures`.

[presto-native-dependency]: https://hub.docker.com/r/prestodb/presto-native-dependency
[Task]: https://taskfile.dev
[velox-deps-setup]: https://github.com/facebookincubator/velox#setting-up-dependencies
