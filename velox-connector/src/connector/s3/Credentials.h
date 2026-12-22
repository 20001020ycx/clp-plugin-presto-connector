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

#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace facebook::velox::connector::clp::s3 {
struct Credentials {
    std::string accessKeyId;
    std::string secretAccessKey;
    std::string sessionToken;
    std::optional<std::chrono::system_clock::time_point> expiration;
};

/// Returns one consistent snapshot per call. Throws if credentials are unavailable.
using CredentialsProvider = std::function<Credentials()>;

/// Creates a thread-safe provider. Copies share the same SDK chain and refresh state.
/// @throws std::runtime_error if the AWS SDK cannot be initialized.
CredentialsProvider makeDefaultCredentialsProvider();
}  // namespace facebook::velox::connector::clp::s3
