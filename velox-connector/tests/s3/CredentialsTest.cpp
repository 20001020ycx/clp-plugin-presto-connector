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

#include "connector/s3/Credentials.h"

#include <barrier>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

namespace facebook::velox::connector::clp::s3 { namespace {
class CredentialsTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(nullptr, std::getenv("CLP_TEST_ISOLATED_AWS"))
                << "Use CTest to isolate the SDK from host profiles and metadata.";
    }
};

TEST_F(CredentialsTest, missingCredentials) {
    auto const provider = makeDefaultCredentialsProvider();
    EXPECT_THROW(provider(), std::runtime_error);
}

TEST_F(CredentialsTest, staticEnvironmentKeys) {
    auto const provider = makeDefaultCredentialsProvider();
    auto const credentials = provider();
    EXPECT_EQ("example-id", credentials.accessKeyId);
    EXPECT_EQ("example-secret", credentials.secretAccessKey);
    EXPECT_TRUE(credentials.sessionToken.empty());
    EXPECT_FALSE(credentials.expiration.has_value());
}

TEST_F(CredentialsTest, missingSessionToken) {
    auto const provider = makeDefaultCredentialsProvider();
    EXPECT_THROW(provider(), std::runtime_error);
}

TEST_F(CredentialsTest, refresh) {
    CredentialsProvider provider;
    {
        auto const first = makeDefaultCredentialsProvider();
        provider = makeDefaultCredentialsProvider();
        EXPECT_THROW(provider(), std::runtime_error);
    }

    // The surviving catalog must still be able to refresh over HTTP.
    constexpr int kCallers = 16;
    std::barrier start{kCallers};
    std::vector<std::future<Credentials>> lookups;
    for (int i = 0; i < kCallers; ++i) {
        lookups.emplace_back(std::async(std::launch::async, [provider, &start] {
            start.arrive_and_wait();
            return provider();
        }));
    }
    for (auto& lookup : lookups) {
        auto const credentials = lookup.get();
        EXPECT_EQ("id-2", credentials.accessKeyId);
        EXPECT_EQ("secret-2", credentials.secretAccessKey);
        EXPECT_EQ("token-2", credentials.sessionToken);
        EXPECT_TRUE(credentials.expiration.has_value());
    }
    // A later lookup must reuse the SDK cache, not fetch a third snapshot.
    EXPECT_EQ("id-2", provider().accessKeyId);
}
}}  // namespace facebook::velox::connector::clp::s3
