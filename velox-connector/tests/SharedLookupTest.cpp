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

#include "connector/s3/SharedLookup.h"

#include <chrono>
#include <future>
#include <optional>
#include <stdexcept>

#include <gtest/gtest.h>

namespace facebook::velox::connector::clp::s3 { namespace {
TEST(SharedLookupTest, sharesFailuresOnlyUntilTheRequestCompletes) {
    detail::SharedLookup lookup;
    std::promise<void> started;
    std::promise<void> release;
    auto first = std::async(std::launch::async, [&] {
        return lookup.resolve([&]() -> Credentials {
            started.set_value();
            release.get_future().wait_for(std::chrono::seconds{30});
            throw std::runtime_error("Refresh failed");
        });
    });

    started.get_future().wait();
    auto waiting = lookup.resolve([] { return Credentials{}; });
    release.set_value();
    EXPECT_THROW(first.get().get(), std::runtime_error);
    EXPECT_THROW(waiting.get(), std::runtime_error);

    // A completed lookup must not hide a later change of session.
    for (auto const* token : {"recovered", "rotated"}) {
        auto result = lookup.resolve([token] {
            return Credentials{"id", "secret", token, std::nullopt};
        });
        EXPECT_EQ(token, result.get().sessionToken);
    }
}
}}  // namespace facebook::velox::connector::clp::s3
