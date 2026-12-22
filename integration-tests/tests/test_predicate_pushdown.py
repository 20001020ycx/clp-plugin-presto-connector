"""Predicate pushdown: scalar, nested, and via the CLP_GET_* UDFs."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient

pytestmark = pytest.mark.pushdown

# Matches exactly one record, whose userId is absent.
_POST_200 = "WHERE method = 'POST' AND status = 200"

# Of the WARNING/ERROR records, only the storage disk_usage one also satisfies the type/subtype
# clause.
_NESTED = (
    "WHERE event.severity IN ('WARNING','ERROR')"
    " AND ((event.type = 'network' AND event.subtype = 'connection')"
    " OR (event.type = 'storage' AND event.subtype LIKE 'disk%'))"
)


@pytest.mark.parametrize(
    "table",
    [
        pytest.param("http_logs", marks=pytest.mark.archive, id="archive"),
        pytest.param("http_logs_ir", marks=pytest.mark.ir, id="ir"),
    ],
)
def test_scalar_predicates(client: PrestoClient, table: str) -> None:
    """A conjunction over two scalar columns reaches the archives on both split types."""
    rows = client.run(f"SELECT requestId, userId, path FROM clp.default.{table} {_POST_200}")
    assert rows == [["req-106", None, "/auth/login"]]


@pytest.mark.parametrize(
    "table",
    [
        pytest.param("nested_events", marks=pytest.mark.archive, id="archive"),
        pytest.param("nested_events_ir", marks=pytest.mark.ir, id="ir"),
    ],
)
def test_nested_predicates(client: PrestoClient, table: str) -> None:
    """Predicates over nested object fields push down the same way that scalar ones do."""
    rows = client.run(f"SELECT event.type, event.subtype FROM clp.default.{table} {_NESTED}")
    assert rows == [["storage", "disk_usage"]]


@pytest.mark.archive
def test_negated_like_over_mixed_string_types(client: PrestoClient) -> None:
    """
    A NOT LIKE ANDed with an OR of LIKEs filters a column stored both as a ClpString and as a
    VarString.

    `line` is a ClpString in records that contain a space and a VarString in records that don't.
    `'% [%'` contains a space, so it can match only ClpString values, while `'%Exception%'` and
    `'%BlockPlacementPolicy%'` can match either type.
    """
    rows = client.run(
        "SELECT line FROM clp.default.mixed_string_types"
        " WHERE (line LIKE '% [%' OR line LIKE '%Exception%')"
        " AND line NOT LIKE '%BlockPlacementPolicy%'"
    )
    assert sorted(rows) == [
        ["ERROR IOException while reading a block"],
        ["INFO [main] Starting the name node"],
        ["java.lang.IllegalStateException"],
    ]


@pytest.mark.parametrize(
    "table",
    [
        pytest.param("http_logs", marks=pytest.mark.archive, id="archive"),
        pytest.param("http_logs_ir", marks=pytest.mark.ir, id="ir"),
    ],
)
def test_between_inside_or(client: PrestoClient, table: str) -> None:
    """
    A BETWEEN that is one branch of an OR keeps both of its bounds within that branch.

    req-105 is a GET that took 155 ms, so it satisfies the first branch while exceeding the range's
    upper bound.
    """
    rows = client.run(
        f"SELECT requestId FROM clp.default.{table}"
        " WHERE method = 'GET' OR responseTimeMs BETWEEN 100 AND 130"
        " ORDER BY requestId"
    )
    assert rows == [
        ["req-100"],
        ["req-101"],
        ["req-102"],
        ["req-105"],
        ["req-107"],
        ["req-108"],
        ["req-109"],
    ]


@pytest.mark.udf
@pytest.mark.archive
def test_not_between_through_udf(client: PrestoClient) -> None:
    """A NOT BETWEEN on a CLP_GET_* value keeps the records on both sides of the range."""
    rows = client.run(
        "SELECT CLP_GET_STRING('requestId'), CLP_GET_BIGINT('responseTimeMs')"
        " FROM clp.default.http_logs"
        " WHERE CLP_GET_BIGINT('responseTimeMs') NOT BETWEEN 30 AND 100"
        " ORDER BY 1"
    )
    assert rows == [
        ["req-100", 25],
        ["req-101", 110],
        ["req-102", 18],
        ["req-105", 155],
        ["req-108", 128],
    ]


@pytest.mark.udf
def test_predicates_through_udfs(client: PrestoClient) -> None:
    """Runs the same predicate through the CLP_GET_* UDFs, so that both access paths are covered."""
    rows = client.run(
        "SELECT CLP_GET_STRING('requestId'), CLP_GET_STRING('path')"
        " FROM clp.default.multi_archive"
        " WHERE CLP_GET_STRING('method') = 'POST' AND CLP_GET_BIGINT('status') = 200"
    )
    assert rows == [["req-106", "/auth/login"]]


@pytest.mark.udf
@pytest.mark.archive
def test_timestamp_range_through_udf(client: PrestoClient) -> None:
    """
    A range on CLP_GET_TIMESTAMP keeps only the records whose timestamp falls inside it.

    req-103 falls exactly on the excluded upper bound.
    """
    rows = client.run(
        "SELECT CLP_GET_STRING('requestId'), CLP_GET_TIMESTAMP('timestamp')"
        " FROM clp.default.multi_archive"
        " WHERE CLP_GET_TIMESTAMP('timestamp') >= TIMESTAMP '2025-04-30 08:45:00'"
        " AND CLP_GET_TIMESTAMP('timestamp') < TIMESTAMP '2025-04-30 08:45:15'"
        " ORDER BY 2"
    )
    assert rows == [
        ["req-100", "2025-04-30 08:45:00.000"],
        ["req-101", "2025-04-30 08:45:05.000"],
        ["req-102", "2025-04-30 08:45:10.000"],
    ]


def test_array_field(client: PrestoClient) -> None:
    """
    Array elements come back JSON-quoted, and this test asserts that as it stands.

    Whether `"filesystem"` should really carry embedded quotes is worth a separate look.
    """
    rows = client.run(
        "SELECT event.tags FROM clp.default.nested_events WHERE event.type = 'storage'"
    )
    assert rows == [[['"filesystem"', '"monitoring"']]]


@pytest.mark.udf
def test_explore_not_between_with_missing_field(client: PrestoClient) -> None:
    """Exploration only: multi_archive also holds records without responseTimeMs."""
    rows = client.run(
        "SELECT CLP_GET_STRING('requestId'), CLP_GET_BIGINT('responseTimeMs')"
        " FROM clp.default.multi_archive"
        " WHERE CLP_GET_BIGINT('responseTimeMs') NOT BETWEEN 30 AND 100"
        " ORDER BY 1"
    )
    assert rows == [
        ["req-100", 25],
        ["req-101", 110],
        ["req-102", 18],
        ["req-105", 155],
        ["req-108", 128],
    ]


@pytest.mark.udf
def test_explore_not_equal_with_missing_field(client: PrestoClient) -> None:
    """Exploration only: != on a field that some records lack."""
    rows = client.run(
        "SELECT count(*) FROM clp.default.multi_archive WHERE CLP_GET_BIGINT('status') != 200"
    )
    assert rows == [[2]]
