/*
 * Copyright (c) Facebook, Inc. and its affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "connector/ClpCachePredicate.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <limits>

namespace facebook::velox::connector::clp {
namespace {
using Predicate = ClpCachePredicate;
using Atom = Predicate::Atom;

class Parser {
 public:
  explicit Parser(std::string_view input) : input_(input), rest_(input) {}

  std::optional<Predicate> parse() {
    // Decline ambiguous runs of backslashes immediately preceding a quote.
    if (rest_.size() > 8192 || rest_.find(R"(\\")") != std::string_view::npos) {
      return std::nullopt;
    }
    auto result = disjunction(0);
    spaces();
    return rest_.empty() ? result : std::nullopt;
  }

 private:
  void spaces() {
    while (!rest_.empty() && rest_.front() == ' ') {
      rest_.remove_prefix(1);
    }
  }

  bool consume(std::string_view token) {
    spaces();
    if (rest_.substr(0, token.size()) != token) {
      return false;
    }
    rest_.remove_prefix(token.size());
    return true;
  }

  // Keep the encoded spelling. Two different match patterns are never assumed
  // to contain one another, including escaped wildcard and Unicode patterns.
  std::optional<std::string_view> quoted() {
    spaces();
    if (rest_.empty() || rest_.front() != '"') {
      return std::nullopt;
    }
    for (size_t i = 1; i < rest_.size(); ++i) {
      if (rest_[i] == '\\') {
        ++i;
      } else if (rest_[i] == '"') {
        auto value = rest_.substr(1, i - 1);
        rest_.remove_prefix(i + 1);
        return value;
      }
    }
    return std::nullopt;
  }

  std::optional<Predicate> term(size_t depth) {
    if (depth > 64 || ++nodes_ > 256) {
      return std::nullopt;
    }
    if (consume("(")) {
      auto result = disjunction(depth + 1);
      return result && consume(")") ? result : std::nullopt;
    }
    constexpr std::string_view chars =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.";
    auto end = rest_.find_first_not_of(chars);
    if (end == 0 || end == rest_.npos) {
      return std::nullopt;
    }
    Atom atom{Atom::StringMatch, std::string(rest_.substr(0, end)), {}};
    rest_.remove_prefix(end);
    if (consume(":")) {
      auto pattern = quoted();
      if (!pattern) {
        return std::nullopt;
      }
      atom.pattern = *pattern;
    } else {
      if (consume(">=")) {
        atom.kind = Atom::AtLeast;
      } else if (consume("<")) {
        atom.kind = Atom::Before;
      } else {
        return std::nullopt;
      }
      if (!consume("timestamp(")) {
        return std::nullopt;
      }
      auto number = quoted();
      if (!number || !consume(",") || quoted() != R"(\L)" || !consume(")")) {
        return std::nullopt;
      }
      atom.literalOffset = number->data() - input_.data();
      atom.literalLength = number->size();
      auto last = number->data() + number->size();
      auto [endptr, error] = std::from_chars(number->data(), last, atom.epoch);
      // The OSS KQL reader represents timestamp literals in signed nanoseconds.
      constexpr int64_t nanosPerMillis = 1'000'000;
      if (error != std::errc() || endptr != last ||
          atom.epoch < std::numeric_limits<int64_t>::min() / nanosPerMillis ||
          atom.epoch > std::numeric_limits<int64_t>::max() / nanosPerMillis) {
        return std::nullopt;
      }
    }
    return Predicate{{{std::move(atom)}}};
  }

  std::optional<Predicate> conjunction(size_t depth) {
    auto left = term(depth);
    while (left && consume("AND ")) {
      auto right = term(depth);
      if (!right) {
        return std::nullopt;
      }
      left->clauses.insert(
          left->clauses.end(),
          std::make_move_iterator(right->clauses.begin()),
          std::make_move_iterator(right->clauses.end()));
    }
    return left;
  }

  std::optional<Predicate> disjunction(size_t depth) {
    auto left = conjunction(depth);
    while (left && consume("OR ")) {
      auto right = conjunction(depth);
      if (!right || left->clauses.size() != 1 || right->clauses.size() != 1) {
        return std::nullopt;
      }
      auto& terms = right->clauses.front();
      left->clauses.front().insert(
          left->clauses.front().end(),
          std::make_move_iterator(terms.begin()),
          std::make_move_iterator(terms.end()));
    }
    return left;
  }

  const std::string_view input_;
  std::string_view rest_;
  size_t nodes_{0};
};
} // namespace

std::optional<ClpCachePredicate> ClpCachePredicate::parse(
    std::string_view kql) {
  return Parser(kql).parse();
}

void ClpCachePredicate::normalizeTimeWindow(
    std::string& kql,
    std::string_view path,
    int64_t minMillis,
    int64_t endMillis) {
  if (minMillis >= endMillis) {
    return;
  }
  const auto parsed = parse(kql);
  if (!parsed) {
    return;
  }
  // Parsing preserves source order. Replace literals backwards to keep their
  // offsets valid. Retaining the comparison also preserves missing timestamps.
  for (auto clause = parsed->clauses.rbegin(); clause != parsed->clauses.rend();
       ++clause) {
    for (auto atom = clause->rbegin(); atom != clause->rend(); ++atom) {
      if (atom->field != path || atom->kind == Atom::StringMatch) {
        continue;
      }
      const auto bound = atom->kind == Atom::AtLeast
          ? std::max(minMillis, atom->epoch)
          : std::min(endMillis, atom->epoch);
      if (bound != atom->epoch) {
        kql.replace(
            atom->literalOffset, atom->literalLength, std::to_string(bound));
      }
    }
  }
}

bool ClpCachePredicate::Atom::implies(const Atom& other) const {
  if (field != other.field || kind != other.kind) {
    return false;
  }
  switch (kind) {
    case AtLeast:
      return epoch >= other.epoch;
    case Before:
      return epoch <= other.epoch;
    case StringMatch:
      return pattern == other.pattern;
  }
  return false;
}

bool ClpCachePredicate::implies(const ClpCachePredicate& broader) const {
  // Each old OR-clause needs a new clause in which every alternative
  // implies at least one old alternative. This proof can safely decline reuse.
  for (const auto& oldClause : broader.clauses) {
    bool covered =
        std::any_of(clauses.begin(), clauses.end(), [&](const auto& clause) {
          return std::all_of(
              clause.begin(), clause.end(), [&](const auto& term) {
                return std::any_of(
                    oldClause.begin(), oldClause.end(), [&](const auto& old) {
                      return term.implies(old);
                    });
              });
        });
    if (!covered) {
      return false;
    }
  }
  return true;
}
} // namespace facebook::velox::connector::clp
