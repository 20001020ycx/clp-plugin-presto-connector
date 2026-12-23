"""Verify decoded archive cache capture, replay and session controls on a native worker."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from prestodb.exceptions import PrestoQueryError

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient


def cache_metric(metrics: dict[str, int], name: str) -> int:
    """Sum the metric across table scans."""
    return sum(value for key, value in metrics.items() if key.endswith(f"clp.decodeCache.{name}"))


@pytest.mark.parametrize("catalog", ["clp", "clp_s3"])
def test_cached_pages_with_smaller_scan_batches(
    client: PrestoClient, catalog: str
) -> None:
    """Cached archive pages replay nested rows, arrays and nulls."""
    sql = f"SELECT * FROM {catalog}.default.nested_events"
    bypass = {f"{catalog}.decode_cache_enabled": "false"}
    expected = sorted(str(row) for row in client.run(sql, bypass))
    assert len(expected) > 3

    capture = {
        "preferred_output_batch_rows": "3",
        "max_output_batch_rows": "3",
    }
    if catalog == "clp":
        capture["clp.decode_cache_clear"] = "true"
    rows, metrics = client.run_with_metrics(sql, capture)
    assert sorted(str(row) for row in rows) == expected
    if catalog == "clp":
        assert cache_metric(metrics, "inserts") == 1
    else:
        assert cache_metric(metrics, "inserts") + cache_metric(metrics, "hits") == 1

    rows, metrics = client.run_with_metrics(
        sql, {"preferred_output_batch_rows": "1", "max_output_batch_rows": "1"}
    )
    assert sorted(str(row) for row in rows) == expected
    assert cache_metric(metrics, "hits") == 1


def test_filtered_cache_controls(client: PrestoClient) -> None:
    """Selective scans survive empty input batches and bypassing avoids reads and writes."""
    sql = (
        "SELECT requestId, userId FROM clp.default.http_logs"
        " WHERE method = 'POST' AND status = 200"
    )
    controls = {"clp.decode_cache_clear": "true", "clp.decode_cache_enabled": "false"}
    expected, metrics = client.run_with_metrics(sql, controls)
    assert expected == [["req-106", None]]
    assert cache_metric(metrics, "inserts") == 0
    assert cache_metric(metrics, "hits") == 0

    rows, metrics = client.run_with_metrics(
        sql, {"preferred_output_batch_rows": "1", "max_output_batch_rows": "1"}
    )
    assert rows == expected
    assert cache_metric(metrics, "misses") == 1
    assert cache_metric(metrics, "inserts") == 1

    rows, metrics = client.run_with_metrics(sql, {"clp.decode_cache_stats": "true"})
    assert rows == expected
    assert cache_metric(metrics, "hits") == 1


def test_capacity_change_evicts_and_limits_capture(client: PrestoClient) -> None:
    """Shrinking below the entry size evicts the hit and prevents a replacement."""
    sql = "SELECT * FROM clp.default.http_logs"
    expected, metrics = client.run_with_metrics(sql, {"clp.decode_cache_clear": "true"})
    assert cache_metric(metrics, "inserts") == 1
    try:
        for session in ({"clp.decode_cache_bytes": "128"}, {}):
            rows, metrics = client.run_with_metrics(sql, session)
            assert sorted(map(str, rows)) == sorted(map(str, expected))
            assert cache_metric(metrics, "hits") == 0
            assert cache_metric(metrics, "inserts") == 0
    finally:
        # Restore the integration worker's default directory budget.
        client.run(sql, {"clp.decode_cache_bytes": str(512 << 20)})


def test_replay_empty_split(client: PrestoClient) -> None:
    """An exhausted archive split can cache a zero-row result."""
    sql = "SELECT requestId FROM clp.default.http_logs WHERE status = 999"
    rows, metrics = client.run_with_metrics(sql, {"clp.decode_cache_clear": "true"})
    assert rows == []
    assert cache_metric(metrics, "inserts") == 1
    rows, metrics = client.run_with_metrics(sql)
    assert rows == []
    assert cache_metric(metrics, "hits") == 1


def test_ir_splits_are_not_cached(client: PrestoClient) -> None:
    """IR scans bypass the decoded cache."""
    sql = "SELECT requestId FROM clp.default.http_logs_ir"
    expected = sorted(client.run(sql))
    rows, metrics = client.run_with_metrics(sql, {"clp.decode_cache_clear": "true"})
    assert sorted(rows) == expected
    assert cache_metric(metrics, "hits") == 0
    assert cache_metric(metrics, "misses") == 0
    assert cache_metric(metrics, "inserts") == 0
    rows, metrics = client.run_with_metrics(sql)
    assert sorted(rows) == expected
    assert cache_metric(metrics, "hits") == 0


@pytest.mark.parametrize(
    "control", ["decode_cache_clear", "decode_cache_bytes", "decode_cache_stats"]
)
def test_management_requires_opt_in(client: PrestoClient, control: str) -> None:
    """The immutable S3 catalog permits caching and has management disabled."""
    with pytest.raises(PrestoQueryError, match="management is disabled"):
        client.run(
            "SELECT status FROM clp_s3.default.http_logs",
            {f"clp_s3.{control}": "128" if control == "decode_cache_bytes" else "true"},
        )


def test_management_is_catalog_local(client: PrestoClient) -> None:
    """A clear and resize on the filesystem catalog leave the S3 entry available."""
    sql = "SELECT requestId FROM clp_s3.default.http_logs"
    expected = sorted(client.run(sql))
    local_sql = "SELECT status FROM clp.default.http_logs"
    with pytest.raises(PrestoQueryError, match="decode_cache_bytes must be between"):
        client.run(local_sql, {"clp.decode_cache_bytes": str((512 << 20) + 1)})
    try:
        client.run(local_sql, {"clp.decode_cache_clear": "true", "clp.decode_cache_bytes": "128"})
        rows, metrics = client.run_with_metrics(sql)
        assert sorted(rows) == expected
        assert cache_metric(metrics, "hits") == 1
    finally:
        client.run(local_sql, {"clp.decode_cache_bytes": str(512 << 20)})


def test_evicts_a_batch_at_the_entry_limit(client: PrestoClient) -> None:
    """The thirteenth distinct split key frees two slots in the twelve-entry test cache."""

    def sql(status: int) -> str:
        return f"SELECT requestId FROM clp.default.http_logs WHERE status = {status}"

    for index in range(13):
        _, metrics = client.run_with_metrics(
            sql(600 + index), {"clp.decode_cache_clear": "true"} if index == 0 else {}
        )
        assert cache_metric(metrics, "inserts") == 1
    # The second-oldest key would still hit if eviction only freed one slot.
    _, metrics = client.run_with_metrics(sql(601))
    assert cache_metric(metrics, "misses") == 1
    _, metrics = client.run_with_metrics(sql(602))
    assert cache_metric(metrics, "hits") == 1


@pytest.mark.archive
def test_empty_archive_covers_new_projection_and_narrower_filter(client: PrestoClient) -> None:
    """A complete zero-page scan covers another projection of equal or narrower KQL."""
    source = " FROM clp.default.http_logs WHERE "
    absent = "method = 'no-such-method'"
    assert (
        client.run("SELECT requestId" + source + absent, {"clp.decode_cache_clear": "true"}) == []
    )
    for predicate in (absent, absent + " AND path LIKE '%api%'"):
        sql = "SELECT userId, path" + source + predicate
        rows, metrics = client.run_with_metrics(sql)
        assert rows == client.run(sql, {"clp.decode_cache_enabled": "false"}) == []
        assert cache_metric(metrics, "hits") == cache_metric(metrics, "emptyCoveringHits") == 1
    for predicate in ("method = 'GET'", "(" + absent + " OR method = 'POST')"):
        sql = "SELECT userId, path" + source + predicate + " ORDER BY 1, 2"
        expected = client.run(sql, {"clp.decode_cache_enabled": "false"})
        assert expected
        rows, metrics = client.run_with_metrics(sql)
        assert rows == expected
        assert cache_metric(metrics, "hits") == 0


@pytest.mark.archive
def test_sql_residual_does_not_prove_empty_archive(client: PrestoClient) -> None:
    """The cache contains rows seen by the reader before the residual SQL filter."""
    source = " FROM clp.default.http_logs WHERE method = 'GET'"
    assert (
        client.run(
            "SELECT requestId" + source + " AND length(requestId) > 10000",
            {"clp.decode_cache_clear": "true"},
        )
        == []
    )
    sql = "SELECT path" + source + " ORDER BY 1"
    rows, metrics = client.run_with_metrics(sql)
    assert rows == client.run(sql, {"clp.decode_cache_enabled": "false"})
    assert rows
    assert cache_metric(metrics, "hits") == 0


@pytest.mark.archive
def test_replay_equivalent_and_refine_narrower_time_windows(client: PrestoClient) -> None:
    """An equivalent pan replays directly; a real event boundary needs row filtering."""

    def window(start: str, end: str) -> str:
        return (
            "SELECT id FROM clp.default.cache_time_range "
            f"WHERE ts >= TIMESTAMP '2025-04-30 {start}' AND ts < TIMESTAMP '2025-04-30 {end}' "
            "ORDER BY id"
        )

    broad = window("08:40:00", "08:50:00")
    assert client.run(broad, {"clp.decode_cache_clear": "true"}) == [
        ["first"],
        ["last"],
        ["middle"],
    ]
    for sql, ids, refined in [
        (window("08:44:00", "08:46:00"), ["first", "last", "middle"], 0),
        (window("08:45:01", "08:45:02"), ["middle"], 1),
    ]:
        rows, metrics = client.run_with_metrics(sql)
        assert rows == client.run(sql, {"clp.decode_cache_enabled": "false"}) == [[i] for i in ids]
        assert cache_metric(metrics, "coveringHits") == 1
        assert cache_metric(metrics, "refinedHits") == refined
        assert cache_metric(metrics, "emptyCoveringHits") == 0


@pytest.mark.archive
def test_legacy_archive_uses_exact_time_windows(client: PrestoClient) -> None:
    """Older archive bounds have no guaranteed millisecond unit."""
    query = "SELECT requestId FROM clp.default.http_logs WHERE timestamp < TIMESTAMP "
    prime = query + "'2025-05-02 00:00:00' ORDER BY 1"
    expected = client.run(prime, {"clp.decode_cache_clear": "true"})
    assert expected
    pan = query + "'2025-05-01 00:00:00' ORDER BY 1"
    rows, metrics = client.run_with_metrics(pan)
    assert rows == client.run(pan, {"clp.decode_cache_enabled": "false"}) == expected
    assert cache_metric(metrics, "hits") == 0


@pytest.mark.archive
def test_refine_complete_pages_before_sort_and_limit(client: PrestoClient) -> None:
    """A narrow scan can return rows outside the priming query's SQL LIMIT."""
    source = (
        "SELECT ts, id FROM clp.default.cache_time_range "
        "WHERE ts >= TIMESTAMP '2025-04-30 08:45:00' "
    )
    broad = source + "AND (id LIKE '%i%' OR id = 'last') ORDER BY ts LIMIT 1"
    narrow = (
        source + "AND ts < TIMESTAMP '2025-04-30 08:45:02' "
        "AND id LIKE '%i%' AND id LIKE 'm_ddle' ORDER BY ts LIMIT 1"
    )
    # Each cached page holds one row. Replay must continue past empty pages.
    first = client.run(
        broad,
        {
            "clp.decode_cache_clear": "true",
            "preferred_output_batch_rows": "1",
            "max_output_batch_rows": "1",
        },
    )
    assert [r[1] for r in first] == ["first"]
    rows, stats = client.run_with_metrics(narrow)
    assert rows == client.run(narrow, {"clp.decode_cache_enabled": "false"})
    assert [r[1] for r in rows] == ["middle"]
    assert cache_metric(stats, "refinedHits") == 1
    assert cache_metric(stats, "emptyCoveringHits") == cache_metric(stats, "misses") == 0
    # The narrow result cannot supply the broader one.
    client.run(narrow, {"clp.decode_cache_clear": "true"})
    rows, stats = client.run_with_metrics(broad)
    assert rows == first
    assert cache_metric(stats, "hits") == 0


@pytest.mark.archive
@pytest.mark.parametrize(
    ("table", "fields"),
    [
        ("http_logs", ["userId", "timestamp", "path"]),
        ("nested_events", ["event", "timestamp"]),
        ("http_logs", ["CLP_GET_STRING('userId')", "CLP_GET_STRING('path')"]),
    ],
)
def test_exact_hit_with_reordered_columns(
    client: PrestoClient, table: str, fields: list[str]
) -> None:
    """Reordered scans share a canonical layout and map rows back to the query."""
    source = f" FROM clp.default.{table}"
    query = "SELECT " + ", ".join(fields) + source
    cold, stats = client.run_with_metrics(query, {"clp.decode_cache_clear": "true"})
    assert cold
    assert cache_metric(stats, "misses") == cache_metric(stats, "inserts") == 1

    query = "SELECT " + ", ".join(fields[1:] + fields[:1]) + source
    warm, stats = client.run_with_metrics(
        query, {"preferred_output_batch_rows": "1", "max_output_batch_rows": "1"}
    )
    assert sorted(str(row) for row in warm) == sorted(
        str(row[1:] + row[:1]) for row in cold
    )
    assert cache_metric(stats, "hits") == 1
    assert cache_metric(stats, "misses") == cache_metric(stats, "coveringHits") == 0


@pytest.mark.archive
def test_covering_hit_maps_projection_subset(client: PrestoClient) -> None:
    """A canonical entry serves any projection whose fields it already contains."""
    source = " FROM clp.default.http_logs"
    broad = "SELECT path, requestId, userId" + source
    _, stats = client.run_with_metrics(broad, {"clp.decode_cache_clear": "true"})
    assert cache_metric(stats, "misses") == cache_metric(stats, "inserts") == 1

    narrow = "SELECT userId, path" + source
    rows, stats = client.run_with_metrics(
        narrow, {"preferred_output_batch_rows": "1", "max_output_batch_rows": "1"}
    )
    expected = client.run(narrow, {"clp.decode_cache_enabled": "false"})
    assert sorted(str(row) for row in rows) == sorted(str(row) for row in expected)
    assert cache_metric(stats, "hits") == cache_metric(stats, "coveringHits") == 1
    assert cache_metric(stats, "misses") == cache_metric(stats, "refinedHits") == 0


@pytest.mark.archive
def test_covering_hit_filters_and_maps_projection_subset(client: PrestoClient) -> None:
    """A narrower predicate filters selected cached columns in the stored layout."""
    source = " FROM clp.default.http_logs WHERE "
    broad = (
        "SELECT path, requestId, userId"
        + source
        + "(method = 'GET' OR method = 'POST')"
    )
    _, stats = client.run_with_metrics(broad, {"clp.decode_cache_clear": "true"})
    assert cache_metric(stats, "misses") == cache_metric(stats, "inserts") == 1

    narrow = "SELECT userId, path" + source + "method = 'GET'"
    rows, stats = client.run_with_metrics(
        narrow, {"preferred_output_batch_rows": "1", "max_output_batch_rows": "1"}
    )
    expected = client.run(narrow, {"clp.decode_cache_enabled": "false"})
    assert expected
    assert sorted(str(row) for row in rows) == sorted(str(row) for row in expected)
    assert (
        cache_metric(stats, "hits")
        == cache_metric(stats, "coveringHits")
        == cache_metric(stats, "refinedHits")
        == 1
    )
    assert cache_metric(stats, "misses") == cache_metric(stats, "inserts") == 0
