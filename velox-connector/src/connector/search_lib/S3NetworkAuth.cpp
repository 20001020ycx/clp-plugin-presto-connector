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

#include "connector/search_lib/S3NetworkAuth.h"

#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "clp/aws/AwsAuthenticationSigner.hpp"
#include "clp_s/InputConfig.hpp"
#include "connector/search_lib/S3Credentials.h"

namespace facebook::velox::connector::clp::search_lib {

namespace {

/// Gets credentials from `provider` and checks that they can sign a request.
///
/// @param provider
/// @return The credentials.
/// @throw S3AuthenticationError if the credentials can't sign the URL.
S3Credentials getSigningCredentials(S3CredentialsProvider& provider) {
  std::optional<S3Credentials> credentials;
  try {
    credentials = provider.getCredentials();
  } catch (...) {
    // The provider's message may contain credentials or other sensitive
    // details, so it's deliberately dropped.
    throw S3AuthenticationError(
        "Failed to get the AWS credentials for S3 requests.");
  }

  if (false == credentials.has_value()) {
    throw S3AuthenticationError(
        "No AWS credentials are available for S3 requests.");
  }
  if (credentials->accessKeyId.empty() ||
      credentials->secretAccessKey.empty()) {
    throw S3AuthenticationError(
        "The AWS credentials for S3 requests are incomplete.");
  }
  if (credentials->expiration.has_value() &&
      credentials->expiration.value() <= std::chrono::system_clock::now()) {
    throw S3AuthenticationError(
        "The AWS credentials for S3 requests have expired.");
  }
  return std::move(credentials.value());
}

} // namespace

S3AuthenticationError::~S3AuthenticationError() = default;

S3NetworkAuthOption createS3NetworkAuthOption(
    std::shared_ptr<S3CredentialsProvider> provider) {
  if (nullptr == provider) {
    throw std::invalid_argument("The S3 credentials provider can't be null.");
  }

  return S3NetworkAuthOption{std::move(provider)};
}

std::string presignS3Url(
    std::string_view url,
    const S3NetworkAuthOption& auth) {
  if (!auth.provider) {
    throw S3AuthenticationError("Missing S3 credentials provider.");
  }
  auto credentials = getSigningCredentials(*auth.provider);
  std::optional<std::string> token;
  if (!credentials.sessionToken.empty()) {
    token = std::move(credentials.sessionToken);
  }
  try {
    ::clp::aws::AwsAuthenticationSigner signer{
        std::move(credentials.accessKeyId),
        std::move(credentials.secretAccessKey),
        std::move(token)};
    ::clp::aws::S3Url object{std::string{url}};
    std::string signedUrl;
    if (::clp::ErrorCode::ErrorCode_Success ==
        signer.generate_presigned_url(object, signedUrl)) {
      return signedUrl;
    }
  } catch (...) {
    // Do not propagate the URL or credentials from the signer.
  }
  throw S3AuthenticationError("Failed to sign the S3 request.");
}

std::shared_ptr<::clp::ReaderInterface> openS3Reader(
    const clp_s::Path& path,
    const S3NetworkAuthOption& auth) {
  const clp_s::Path request{
      .source = clp_s::InputSource::Network,
      .path = presignS3Url(path.path, auth)};
  auto reader = clp_s::try_create_reader(request, {});
  if (!reader) {
    throw std::runtime_error("Failed to open S3 split.");
  }
  return reader;
}

} // namespace facebook::velox::connector::clp::search_lib
