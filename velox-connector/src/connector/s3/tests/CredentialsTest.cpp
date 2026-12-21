/*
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

#include <cstdlib>
#include <future>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "connector/s3/Credentials.h"

namespace facebook::velox::connector::clp::s3 {
namespace {

class CredentialsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_NE(nullptr, std::getenv("CLP_TEST_ISOLATED_AWS"))
        << "Use CTest to isolate the SDK from host profiles and metadata.";
  }
};

TEST_F(CredentialsTest, missingCredentials) {
  const auto provider = makeDefaultCredentialsProvider();
  EXPECT_THROW(provider(), std::runtime_error);
}

TEST_F(CredentialsTest, overlappingCatalogs) {
  CredentialsProvider second;
  {
    const auto first = makeDefaultCredentialsProvider();
    second = makeDefaultCredentialsProvider();
    EXPECT_EQ("example-id", first().accessKeyId);
  }
  const auto credentials = second();
  EXPECT_EQ("example-secret", credentials.secretAccessKey);
  EXPECT_TRUE(credentials.sessionToken.empty());
  EXPECT_FALSE(credentials.expiration.has_value());
}

TEST_F(CredentialsTest, refresh) {
  const auto provider = makeDefaultCredentialsProvider();
  EXPECT_THROW(provider(), std::runtime_error);
  const auto shortLived = provider();
  EXPECT_EQ("id-2", shortLived.accessKeyId);
  ASSERT_TRUE(shortLived.expiration.has_value());

  // The loopback server counts requests independently of these lookups.
  std::vector<std::future<Credentials>> lookups;
  for (int i = 0; i < 16; ++i) {
    lookups.emplace_back(std::async(std::launch::async, provider));
  }
  for (auto& lookup : lookups) {
    const auto credentials = lookup.get();
    EXPECT_EQ("id-3", credentials.accessKeyId);
    EXPECT_EQ("secret-3", credentials.secretAccessKey);
    EXPECT_EQ("token-3", credentials.sessionToken);
    EXPECT_GT(credentials.expiration, shortLived.expiration);
  }
}

} // namespace
} // namespace facebook::velox::connector::clp::s3
