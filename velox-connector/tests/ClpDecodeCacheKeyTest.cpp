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

#include <filesystem>
#include <fstream>

#include "connector/ClpDecodeCacheKey.h"

namespace facebook::velox::connector::clp {
namespace {

DecodeCacheKeyInput baseInput() {
  DecodeCacheKeyInput input;
  input.splitKind = "archive";
  input.path = "/archives/events/clp/0";
  input.fileIdentity = "identity";
  input.query =
      "timestamp(\"2026-01-01 00:00:00\",\"\\Y-\\m-\\d \\H:\\M:\\S\")";
  input.projection = "projection";
  return input;
}

TEST(ClpDecodeCacheKey, identicalInputsShareAKey) {
  EXPECT_EQ(buildDecodeCacheKey(baseInput()), buildDecodeCacheKey(baseInput()));
}

TEST(ClpDecodeCacheKey, everyComponentChangesTheKey) {
  const std::string base = buildDecodeCacheKey(baseInput());
  const auto changed = [&](auto mutate) {
    auto input = baseInput();
    mutate(input);
    EXPECT_NE(base, buildDecodeCacheKey(input));
  };
  changed([](auto& input) { input.catalog = "other"; });
  changed([](auto& input) { input.splitKind = "ir"; });
  changed([](auto& input) { input.path += ".1"; });
  changed([](auto& input) { input.fileIdentity = "other"; });
  changed([](auto& input) { input.query += " and x: 1"; });
  changed([](auto& input) { input.projection += "x"; });
}

TEST(ClpDecodeCacheKey, lengthPrefixesRemoveAmbiguity) {
  auto first = baseInput();
  first.path = "ab";
  first.fileIdentity = "c";
  auto second = baseInput();
  second.path = "a";
  second.fileIdentity = "bc";
  EXPECT_NE(buildDecodeCacheKey(first), buildDecodeCacheKey(second));
}

TEST(ClpDecodeCacheKey, identityFollowsTheFile) {
  const auto directory =
      std::filesystem::path(::testing::TempDir()) / "clp-decode-cache-key";
  std::filesystem::create_directories(directory);
  EXPECT_TRUE(decodeCacheFileIdentity(directory.string()).empty());
  const auto path = directory / "archive";
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "first";
  }
  const std::string first = decodeCacheFileIdentity(path.string());
  ASSERT_FALSE(first.empty());
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "second";
  }
  const std::string second = decodeCacheFileIdentity(path.string());
  EXPECT_FALSE(second.empty());
  EXPECT_NE(first, second);
  std::filesystem::remove_all(directory);
}

TEST(ClpDecodeCacheKey, missingFileHasNoIdentity) {
  EXPECT_TRUE(
      decodeCacheFileIdentity("/nonexistent/clp-decode-cache/archive").empty());
}

} // namespace
} // namespace facebook::velox::connector::clp
