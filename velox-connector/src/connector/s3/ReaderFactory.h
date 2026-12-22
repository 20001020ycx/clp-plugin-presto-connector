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

#include <memory>
#include <string>
#include <string_view>

#include "connector/s3/Credentials.h"

namespace clp {
class ReaderInterface;
}  // namespace clp

namespace facebook::velox::connector::clp::s3 {
/// Shared by all cursors reading from one S3 catalog.
struct ReaderFactory {
    std::string endPoint;
    std::string bucket;
    CredentialsProvider credentialsProvider;

    /// Signs a new request at open time. The signed URL stays inside the reader.
    /// @throws std::runtime_error on credential, signing or reader creation failure.
    std::shared_ptr<::clp::ReaderInterface> open(std::string_view splitPath) const;
};
}  // namespace facebook::velox::connector::clp::s3
