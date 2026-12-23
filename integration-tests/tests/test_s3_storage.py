"""S3-backed reads: catalogs with different MinIO permissions share one worker."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest
from prestodb.exceptions import PrestoQueryError

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient


@pytest.mark.parametrize(
    "table",
    [
        pytest.param("http_logs", marks=pytest.mark.archive),
        pytest.param("http_logs_ir", marks=pytest.mark.ir),
    ],
)
def test_matches_the_filesystem_catalog(client: PrestoClient, table: str) -> None:
    """All S3 catalogs must return the same rows for objects they can all read."""

    def rows(catalog: str) -> list[str]:
        return sorted(str(row) for row in client.run(f"SELECT * FROM {catalog}.default.{table}"))

    expected = rows("clp")
    assert expected
    assert rows("clp_s3") == expected
    assert rows("clp_s3_restricted") == expected
    assert rows("clp_s3_default") == expected


@pytest.mark.archive
@pytest.mark.ir
def test_default_uses_the_worker_credentials(client: PrestoClient) -> None:
    """Only the worker's identity can read the IR stream but not the archive table."""
    expected = client.scalar("SELECT COUNT(*) FROM clp.default.nested_events_ir")
    assert client.scalar("SELECT COUNT(*) FROM clp_s3_default.default.nested_events_ir") == expected
    with pytest.raises(PrestoQueryError, match="Failed to open S3") as error:
        client.run("SELECT COUNT(*) FROM clp_s3_default.default.multi_archive")
    assert "X-Amz-" not in str(error.value)
    assert "sdk-reader" not in str(error.value)


@pytest.mark.parametrize(
    "table",
    [
        pytest.param("multi_archive", marks=pytest.mark.archive),
        pytest.param("nested_events_ir", marks=pytest.mark.ir),
    ],
)
def test_denied_split_fails_only_the_restricted_catalog(client: PrestoClient, table: str) -> None:
    """A denied object must not turn into an empty split or borrow the other catalog's keys."""
    with pytest.raises(PrestoQueryError, match="Failed to open S3") as error:
        client.run(f"SELECT COUNT(*) FROM clp_s3_restricted.default.{table}")
    assert "X-Amz-" not in str(error.value)
    assert "restricted-reader" not in str(error.value)
    assert client.scalar(f"SELECT COUNT(*) FROM clp_s3.default.{table}") == client.scalar(
        f"SELECT COUNT(*) FROM clp.default.{table}"
    )


@pytest.mark.archive
def test_reads_every_archive_of_a_table(client: PrestoClient) -> None:
    """A table split across archives needs every object fetched, not just the first."""
    assert client.scalar("SELECT COUNT(*) FROM clp_s3.default.multi_archive") == 24


@pytest.mark.archive
@pytest.mark.pushdown
def test_pushed_down_filter(client: PrestoClient) -> None:
    """A filter that reaches the worker proves that the object is decoded, not merely listed."""
    assert client.scalar('SELECT COUNT(*) FROM clp_s3.default.http_logs WHERE "status" = 200') == 8
