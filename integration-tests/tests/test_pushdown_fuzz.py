"""
Randomized predicate pushdown: generated WHERE clauses, checked against the fixture's records.

Each example draws a predicate over a table's columns, runs it through the connector, and compares
the rows that come back with the rows that the predicate selects from the `.ndjson` records the
table was compressed from. The connector answers a WHERE clause by translating it into a CLP query,
so a mismatch means that the translation and the SQL disagree about some record.
"""

from __future__ import annotations

import functools
import json
from pathlib import Path
from typing import Any, TYPE_CHECKING

import pytest
from hypothesis import given
from hypothesis import strategies as st

from clp_presto_integration_tests.predicates import (
    And,
    Between,
    Compare,
    evaluate,
    In,
    IsNull,
    Like,
    Literal,
    Not,
    Or,
    Predicate,
    to_sql,
)

if TYPE_CHECKING:
    from clp_presto_integration_tests.client import PrestoClient

pytestmark = [pytest.mark.fuzz, pytest.mark.pushdown]

# Identifies a record in both the query results and the `.ndjson` file. Every record has one, and
# no two records share a value.
_KEY_COLUMN = "requestId"

# The `schema.json` types that predicates are generated for, by the Python type of their values.
_INT_TYPES = frozenset({"Integer"})
_STRING_TYPES = frozenset({"ClpString", "VarString"})

_COMPARISON_OPERATORS = ("=", "!=", "<", "<=", ">", ">=")
_EQUALITY_OPERATORS = ("=", "!=")


@functools.cache
def _load_records(table_dir: Path) -> tuple[dict[str, Any], ...]:
    """Reads every record that the table's archives were compressed from."""
    records: list[dict[str, Any]] = []
    for path in sorted(table_dir.glob("*.ndjson")):
        with path.open(encoding="utf-8") as lines:
            records.extend(json.loads(line) for line in lines if line.strip())
    return tuple(records)


@functools.cache
def _load_column_values(table_dir: Path, types: frozenset[str]) -> dict[str, tuple[Literal, ...]]:
    """Maps each column whose `schema.json` type is in `types` to its distinct non-null values."""
    with (table_dir / "schema.json").open(encoding="utf-8") as schema:
        columns = [column["name"] for column in json.load(schema) if column["type"] in types]
    records = _load_records(table_dir)
    return {
        column: tuple(
            sorted({record[column] for record in records if record.get(column) is not None})
        )
        for column in columns
    }


def _int_atoms(column: str, values: tuple[Literal, ...]) -> st.SearchStrategy[Predicate]:
    """Predicates over one integer column, with literals on and just beside the stored values."""
    literals = st.sampled_from(
        sorted(
            {value + delta for value in values if isinstance(value, int) for delta in (-1, 0, 1)}
        )
    )
    return st.one_of(
        st.builds(Compare, st.just(column), st.sampled_from(_COMPARISON_OPERATORS), literals),
        st.builds(Between, st.just(column), literals, literals, st.booleans()),
        st.builds(In, st.just(column), st.lists(literals, min_size=1, max_size=3).map(tuple)),
        st.builds(IsNull, st.just(column), st.booleans()),
    )


@st.composite
def _like_patterns(draw: st.DrawFn, values: tuple[Literal, ...]) -> str:
    """A LIKE pattern cut from a stored value, so that it matches at least that value."""
    value = draw(st.sampled_from([value for value in values if isinstance(value, str)]))
    start = draw(st.integers(min_value=0, max_value=len(value) - 1))
    end = draw(st.integers(min_value=start + 1, max_value=len(value)))
    form = draw(st.sampled_from(("prefix", "suffix", "infix", "one-character")))
    if "prefix" == form:
        return value[:end] + "%"
    if "suffix" == form:
        return "%" + value[start:]
    if "infix" == form:
        return "%" + value[start:end] + "%"
    return value[:start] + "_" + value[start + 1 :]


def _string_atoms(column: str, values: tuple[Literal, ...]) -> st.SearchStrategy[Predicate]:
    """Predicates over one string column, with literals from the stored values and one other."""
    literals = st.sampled_from([*values, "no-such-value"])
    return st.one_of(
        st.builds(Compare, st.just(column), st.sampled_from(_EQUALITY_OPERATORS), literals),
        st.builds(In, st.just(column), st.lists(literals, min_size=1, max_size=3).map(tuple)),
        st.builds(IsNull, st.just(column), st.booleans()),
        st.builds(Like, st.just(column), _like_patterns(values), st.booleans()),
    )


def _predicates(table_dir: Path, kinds: str) -> st.SearchStrategy[Predicate]:
    """Predicates over the table's columns of the given kinds, combined with NOT, AND, and OR."""
    atoms: list[st.SearchStrategy[Predicate]] = []
    if kinds in {"integers", "all"}:
        atoms.extend(
            _int_atoms(column, values)
            for column, values in _load_column_values(table_dir, _INT_TYPES).items()
        )
    if kinds in {"strings", "all"}:
        atoms.extend(
            _string_atoms(column, values)
            for column, values in _load_column_values(table_dir, _STRING_TYPES).items()
        )
    return st.recursive(
        st.one_of(atoms),
        lambda children: st.one_of(
            st.builds(Not, children),
            st.lists(children, min_size=2, max_size=3).map(tuple).map(And),
            st.lists(children, min_size=2, max_size=3).map(tuple).map(Or),
        ),
        max_leaves=5,
    )


@pytest.mark.parametrize(
    "table",
    [
        pytest.param("http_logs", marks=pytest.mark.archive, id="archive"),
        pytest.param("http_logs_ir", marks=pytest.mark.ir, id="ir"),
    ],
)
@pytest.mark.parametrize("kinds", ["integers", "strings", "all"])
@given(data=st.data())
def test_pushdown_matches_records(
    client: PrestoClient, fixture_dir: Path, table: str, kinds: str, data: st.DataObject
) -> None:
    """
    A WHERE clause returns exactly the records that its predicate selects from the `.ndjson` file.

    On a mismatch, the same predicate is also evaluated by Presto itself, as a projected column that
    the connector cannot translate. If Presto agrees with the records, the translation is at fault;
    if it doesn't, suspect the generator or `evaluate` instead.
    """
    table_dir = fixture_dir / table
    predicate = data.draw(_predicates(table_dir, kinds), label="predicate")
    sql = to_sql(predicate)

    expected = sorted(
        record[_KEY_COLUMN] for record in _load_records(table_dir) if evaluate(predicate, record)
    )
    pushed_down = sorted(
        row[0] for row in client.run(f"SELECT {_KEY_COLUMN} FROM clp.default.{table} WHERE {sql}")
    )
    if pushed_down == expected:
        return

    evaluated_by_presto = sorted(
        row[0]
        for row in client.run(f"SELECT {_KEY_COLUMN}, ({sql}) FROM clp.default.{table}")
        if row[1] is True
    )
    verdict = (
        "Presto's own evaluation matches the records, so the pushed-down query is wrong."
        if evaluated_by_presto == expected
        else f"Presto's own evaluation also differs ({evaluated_by_presto}), so check the test."
    )
    pytest.fail(
        f"WHERE {sql}\n"
        f"  missing rows:    {sorted(set(expected) - set(pushed_down))}\n"
        f"  unexpected rows: {sorted(set(pushed_down) - set(expected))}\n"
        f"  {verdict}",
        pytrace=False,
    )
