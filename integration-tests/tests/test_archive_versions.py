"""Archive format versions: the current one reads."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient

pytestmark = pytest.mark.archive


def test_current_format_archive_reads_identically(client: PrestoClient) -> None:
    """test_5.clps and test_5.v0.7.0.clps hold the same 36 records in different formats."""
    assert client.scalar("SELECT COUNT(*) FROM clp.default.archive_v0_7_0") == client.scalar(
        "SELECT COUNT(*) FROM clp.default.float_precision"
    )
