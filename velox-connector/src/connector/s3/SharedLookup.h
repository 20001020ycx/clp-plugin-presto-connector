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

#pragma once

#include <future>
#include <mutex>
#include <utility>

#include "connector/s3/Credentials.h"

namespace facebook::velox::connector::clp::s3::detail {
// The SDK caches successful credentials, but a failed refresh can cause every
// waiting split to retry in turn. Share only the current call, including errors.
class SharedLookup {
public:
    std::shared_future<Credentials> resolve(CredentialsProvider lookup) {
        std::unique_lock lock{mutex_};
        if (inFlight_.valid()) {
            return inFlight_;
        }

        std::packaged_task<Credentials()> request{std::move(lookup)};
        auto result = request.get_future().share();
        inFlight_ = result;
        lock.unlock();
        request();
        lock.lock();
        inFlight_ = {};
        return result;
    }

private:
    std::mutex mutex_;
    std::shared_future<Credentials> inFlight_;
};
}  // namespace facebook::velox::connector::clp::s3::detail
