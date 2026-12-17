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

// Free of Velox, so that the S3 authentication tests can link it without the
// Presto worker.

#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "clp_s/InputConfig.hpp"
#include "connector/search_lib/S3Credentials.h"

namespace facebook::velox::connector::clp::search_lib {

/// Thrown when an S3 request can't be authenticated. Its message never contains
/// credentials, URLs, or messages from the credentials provider.
class S3AuthenticationError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;

  ~S3AuthenticationError() override;
};

/// A catalog-specific provider. Never write credentials to the process
/// environment or keep a signed URL in a split.
struct S3NetworkAuthOption {
  std::shared_ptr<S3CredentialsProvider> provider;
};

[[nodiscard]] S3NetworkAuthOption createS3NetworkAuthOption(
    std::shared_ptr<S3CredentialsProvider> provider);

[[nodiscard]] std::string presignS3Url(
    std::string_view url,
    const S3NetworkAuthOption& auth);

/// Sign at reader creation. Propagate failures instead of losing a split.
[[nodiscard]] std::shared_ptr<::clp::ReaderInterface> openS3Reader(
    const clp_s::Path& path,
    const S3NetworkAuthOption& auth);

} // namespace facebook::velox::connector::clp::search_lib
