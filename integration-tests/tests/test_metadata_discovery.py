"""Tests table and column discovery from a directory of archives, with no metadata database."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient

pytestmark = pytest.mark.schema


def test_tables_are_the_fixture_directories(
    client: PrestoClient, fixture_tables: list[str]
) -> None:
    """
    Each directory under the archive directory has a corresponding table that is named
    after the directory name.
    """
    rows = client.run(
        "SELECT table_name FROM clp.information_schema.tables"
        " WHERE table_schema = 'default' ORDER BY 1"
    )
    assert [row[0] for row in rows] == fixture_tables


def test_schema_file_yields_typed_columns(client: PrestoClient) -> None:
    """A table that has a schema.json exposes real typed columns, as a MySQL-backed table would."""
    rows = client.run(
        "SELECT column_name, data_type FROM clp.information_schema.columns"
        " WHERE table_schema = 'default' AND table_name = 'http_logs' ORDER BY 1"
    )
    assert [(row[0], row[1]) for row in rows] == [
        ("method", "varchar"),
        ("path", "varchar"),
        ("requestId", "varchar"),
        ("responseTimeMs", "bigint"),
        ("status", "bigint"),
        ("timestamp", "timestamp"),
        ("userId", "varchar"),
    ]


def test_table_without_schema_file_falls_back_to_json_string(
    client: PrestoClient,
) -> None:
    """A table that has no schema.json exposes only __json_string, which the CLP_GET_* UDFs read."""
    rows = client.run(
        "SELECT column_name FROM clp.information_schema.columns"
        " WHERE table_schema = 'default' AND table_name = 'legacy_archive'"
    )
    assert [row[0] for row in rows] == ["__json_string"]


def test_generated_columns_suggest_typed_accessors(client: PrestoClient) -> None:
    """Only `timestamp` has multiple types; `id` is an ordinary column."""
    rows = client.run(
        "SELECT column_name, comment FROM clp.information_schema.columns"
        " WHERE table_schema = 'default' AND table_name = 'timestamp_evolution' ORDER BY 1"
    )
    assert rows == [
        ["id", None],
        ["timestamp_bigint", "Deprecated. Use CLP_GET_BIGINT('timestamp')."],
        ["timestamp_double", "Deprecated. Use CLP_GET_DOUBLE('timestamp')."],
        ["timestamp_timestamp", "Deprecated. Use CLP_GET_TIMESTAMP('timestamp')."],
        ["timestamp_varchar", "Deprecated. Use CLP_GET_STRING('timestamp')."],
    ]
