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

#include "connector/s3/ReaderFactory.h"

#include <optional>
#include <stdexcept>
#include <utility>

#include "clp/aws/AwsAuthenticationSigner.hpp"
#include "clp/NetworkReader.hpp"
#include "clp/TraceableException.hpp"
#include <glog/logging.h>

#include "connector/s3/ClpS3Url.h"

namespace facebook::velox::connector::clp::s3 {
std::shared_ptr<::clp::ReaderInterface> ReaderFactory::open(std::string_view splitPath) const {
    if (splitPath.empty()) {
        throw std::invalid_argument("The S3 split path cannot be empty.");
    }
    auto credentials = credentialsProvider();
    std::optional<std::string> token;
    if (!credentials.sessionToken.empty()) {
        token = std::move(credentials.sessionToken);
    }
    // Log error codes, not exception messages that may contain request URLs.
    std::string signedUrl;
    ::clp::ErrorCode signingResult;
    try {
        ::clp::aws::AwsAuthenticationSigner signer{
                std::move(credentials.accessKeyId),
                std::move(credentials.secretAccessKey),
                std::move(token)
        };
        ::clp::aws::S3Url object{constructS3Url(endPoint, bucket, splitPath)};
        signingResult = signer.generate_presigned_url(object, signedUrl);
    } catch (::clp::aws::S3Url::OperationFailed const& e) {
        VLOG(2) << "Invalid S3 URL. CLP error code: " << e.get_error_code();
        throw std::runtime_error("Invalid S3 URL.");
    } catch (std::exception const&) {
        throw std::runtime_error("Failed to sign the S3 request.");
    }
    if (::clp::ErrorCode_Success != signingResult) {
        VLOG(2) << "Failed to sign the S3 request. CLP error code: " << signingResult;
        throw std::runtime_error("Failed to sign the S3 request.");
    }

    try {
        return std::make_shared<::clp::NetworkReader>(signedUrl);
    } catch (::clp::TraceableException const& e) {
        VLOG(2) << "Failed to create the S3 network reader. CLP error code: " << e.get_error_code();
    } catch (std::exception const&) {
        // Do not expose transport diagnostics.
    }
    throw std::runtime_error("Failed to create the S3 network reader.");
}
}  // namespace facebook::velox::connector::clp::s3
