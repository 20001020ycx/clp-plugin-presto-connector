"""Archive format versions: v0.7.0 reads."""

from __future__ import annotations

from typing import TYPE_CHECKING

import pytest

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient

pytestmark = pytest.mark.archive


def test_v0_7_0_archive_reads_identically(client: PrestoClient) -> None:
    """test_5.clps and test_5.v0.7.0.clps hold the same 36 records in different formats."""
    expected = client.run("SELECT floatValue FROM clp.default.float_precision ORDER BY 1")
    actual = client.run(
        "SELECT CLP_GET_DOUBLE('floatValue') FROM clp.default.archive_v0_7_0 ORDER BY 1"
    )
    assert len(actual) == 36
    assert actual == expected
