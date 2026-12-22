"""
SQL predicates as data, so that one predicate can be both sent to Presto and evaluated locally.

`to_sql` renders a predicate for a `WHERE` clause. `evaluate` computes what SQL says the predicate
is for one JSON record, using SQL's three-valued logic: a comparison with a field that is absent
or `null` is unknown (`None`), and a `WHERE` clause keeps a row only when its predicate is true.
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Any

Literal = int | str


@dataclass(frozen=True)
class Compare:
    """`column operator literal`, where the operator is one of `=`, `!=`, `<`, `<=`, `>`, `>=`."""

    column: str
    operator: str
    literal: Literal


@dataclass(frozen=True)
class Between:
    """`column [NOT] BETWEEN low AND high`."""

    column: str
    low: int
    high: int
    negated: bool = False


@dataclass(frozen=True)
class In:
    """`column IN (literals...)`."""

    column: str
    literals: tuple[Literal, ...]


@dataclass(frozen=True)
class IsNull:
    """`column IS [NOT] NULL`."""

    column: str
    negated: bool = False


@dataclass(frozen=True)
class Like:
    """`column [NOT] LIKE pattern`, where `%` matches any substring and `_` any one character."""

    column: str
    pattern: str
    negated: bool = False


@dataclass(frozen=True)
class Not:
    """`NOT (operand)`."""

    operand: Predicate


@dataclass(frozen=True)
class And:
    """`(operand AND operand ...)`."""

    operands: tuple[Predicate, ...]


@dataclass(frozen=True)
class Or:
    """`(operand OR operand ...)`."""

    operands: tuple[Predicate, ...]


Predicate = Compare | Between | In | IsNull | Like | Not | And | Or


def to_sql(predicate: Predicate) -> str:
    """Renders `predicate` as a Presto SQL boolean expression."""
    match predicate:
        case Compare(column, operator, literal):
            return f"{column} {operator} {_literal_to_sql(literal)}"
        case Between(column, low, high, negated):
            return f"{column} {_not(negated)}BETWEEN {low} AND {high}"
        case In(column, literals):
            return f"{column} IN ({', '.join(_literal_to_sql(value) for value in literals)})"
        case IsNull(column, negated):
            return f"{column} IS {_not(negated)}NULL"
        case Like(column, pattern, negated):
            return f"{column} {_not(negated)}LIKE {_literal_to_sql(pattern)}"
        case Not(operand):
            return f"NOT ({to_sql(operand)})"
        case And(operands):
            return "(" + " AND ".join(to_sql(operand) for operand in operands) + ")"
        case Or(operands):
            return "(" + " OR ".join(to_sql(operand) for operand in operands) + ")"


def evaluate(predicate: Predicate, record: dict[str, Any]) -> bool | None:
    """
    Evaluates `predicate` for `record` as SQL would.

    :return: Whether the predicate is true or false, or `None` if it is unknown.
    """
    match predicate:
        case Compare(column, operator, literal):
            value = record.get(column)
            return None if value is None else _COMPARISONS[operator](value, literal)
        case Between(column, low, high, negated):
            value = record.get(column)
            return None if value is None else (low <= value <= high) != negated
        case In(column, literals):
            value = record.get(column)
            return None if value is None else value in literals
        case IsNull(column, negated):
            return (record.get(column) is None) != negated
        case Like(column, pattern, negated):
            value = record.get(column)
            return None if value is None else _like_matches(pattern, value) != negated
        case Not(operand):
            result = evaluate(operand, record)
            return None if result is None else not result
        case And(operands):
            results = [evaluate(operand, record) for operand in operands]
            if False in results:
                return False
            return None if None in results else True
        case Or(operands):
            results = [evaluate(operand, record) for operand in operands]
            if True in results:
                return True
            return None if None in results else False


_COMPARISONS = {
    "=": lambda value, literal: value == literal,
    "!=": lambda value, literal: value != literal,
    "<": lambda value, literal: value < literal,
    "<=": lambda value, literal: value <= literal,
    ">": lambda value, literal: value > literal,
    ">=": lambda value, literal: value >= literal,
}


def _not(negated: bool) -> str:
    return "NOT " if negated else ""


def _literal_to_sql(literal: Literal) -> str:
    if isinstance(literal, int):
        return str(literal)
    return "'" + literal.replace("'", "''") + "'"


def _like_matches(pattern: str, value: str) -> bool:
    regex = "".join(
        ".*" if "%" == character else "." if "_" == character else re.escape(character)
        for character in pattern
    )
    return re.fullmatch(regex, value, flags=re.DOTALL) is not None
