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

#include <gtest/gtest.h>

#include "connector/ClpCachePredicate.h"

namespace facebook::velox::connector::clp {
namespace {
TEST(ClpCachePredicateTest, TightensTimeAndRemovesDisjuncts) {
  auto old = ClpCachePredicate::parse(
      R"((a: "X" OR a: "Y") AND (time >= timestamp("-5", "\L") AND time < timestamp("99", "\L")))");
  auto narrow = ClpCachePredicate::parse(
      R"(time < timestamp("90", "\L") AND ((a: "Y") AND time >= timestamp("2", "\L")))");
  ASSERT_TRUE(old);
  ASSERT_TRUE(narrow);
  EXPECT_TRUE(narrow->implies(*old));
  EXPECT_FALSE(old->implies(*narrow));
}

TEST(ClpCachePredicateTest, PreservesFieldPatternAndBooleanMeaning) {
  auto old = ClpCachePredicate::parse(
      R"(service: "dn" AND (msg: "* OR *" OR msg: "a\"b"))");
  ASSERT_TRUE(old);
  for (const char* kql :
       {R"(msg: "a\"b" AND service: "dn")",
        R"(service: "dn" AND msg: "* OR *")"}) {
    auto narrow = ClpCachePredicate::parse(kql);
    ASSERT_TRUE(narrow);
    EXPECT_TRUE(narrow->implies(*old));
  }
  for (const char* kql :
       {R"(service: "dn")",
        R"(service: "dn" OR msg: "a\"b")",
        R"(service: "dn" AND other: "a\"b")",
        R"(service: "dn" AND msg: "a*b")"}) {
    auto other = ClpCachePredicate::parse(kql);
    ASSERT_TRUE(other);
    EXPECT_FALSE(other->implies(*old));
  }
}

TEST(ClpCachePredicateTest, DeclinesUnsupportedOrPartialInput) {
  for (const char* kql :
       {"*",
        "",
        "NOT a: \"b\"",
        "a: \"b\" trailing",
        R"(a: "x" OR (b: "y" AND c: "z"))",
        R"(t < timestamp("2", "\s"))",
        R"(t >= timestamp("10000000000000000000", "\L"))",
        R"(t < timestamp("9223372036855", "\L"))",
        R"(t >= timestamp("-9223372036855", "\L"))",
        R"(a: "x\\")",
        "((a: \"b\")",
        R"($_filename: "file")",
        R"(a: "unclosed)",
        "a: \"b\" AND "}) {
    EXPECT_FALSE(ClpCachePredicate::parse(kql)) << kql;
  }
  EXPECT_FALSE(ClpCachePredicate::parse(
      std::string(100, '(') + "a: \"x\"" + std::string(100, ')')));
}

TEST(
    ClpCachePredicateTest,
    ArchiveWindowChangesOnlyCertifiedTimestampLiterals) {
  std::string original =
      R"k((t >= timestamp("-111", "\L") AND t < timestamp("999", "\L")) AND (msg: "t >= timestamp(\"-111\", \"\\L\")" OR aux < timestamp("999", "\L")))k";
  std::string expected =
      R"k((t >= timestamp("-2", "\L") AND t < timestamp("10", "\L")) AND (msg: "t >= timestamp(\"-111\", \"\\L\")" OR aux < timestamp("999", "\L")))k";
  ClpCachePredicate::normalizeTimeWindow(original, "t", -2, 10);
  EXPECT_EQ(original, expected);
  for (std::string kql :
       {R"(t >= timestamp("0", "\L") AND t < timestamp("9", "\L"))",
        R"(t >= timestamp("-111", "\L") AND NOT a: "b")",
        R"(t < timestamp("10", "\L"))"}) {
    auto key = kql;
    ClpCachePredicate::normalizeTimeWindow(key, "t", -2, 10);
    EXPECT_EQ(key, kql);
  }
}

TEST(ClpCachePredicateTest, ArchiveBoundsAllowARefinementDuringAPan) {
  auto at = [](std::string query, int64_t first, int64_t end) {
    ClpCachePredicate::normalizeTimeWindow(query, "t", first, end);
    return ClpCachePredicate::parse(query).value();
  };
  const std::string open =
      R"(t >= timestamp("0", "\L") AND t < timestamp("30", "\L"))";
  const std::string pan =
      R"(t >= timestamp("5", "\L") AND t < timestamp("35", "\L"))";
  // The first file is clipped by the new lower bound. The second file gains
  // rows at the previous exclusive end, so it still requires a read.
  EXPECT_TRUE(at(pan, 4, 6).implies(at(open, 4, 6)));
  EXPECT_FALSE(at(pan, 29, 31).implies(at(open, 29, 31)));
}
} // namespace
} // namespace facebook::velox::connector::clp
