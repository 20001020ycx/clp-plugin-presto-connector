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

#include <aws/core/auth/AWSCredentials.h>
#include <aws/core/auth/AWSCredentialsProviderChain.h>
#include <aws/core/Aws.h>
#include <aws/crt/io/Bootstrap.h>
#include <aws/crt/io/EventLoopGroup.h>
#include <aws/crt/io/HostResolver.h>

#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "clp/CurlGlobalInstance.hpp"

#include "connector/s3/SharedLookup.h"

namespace facebook::velox::connector::clp::s3 {
namespace {
// The SDK serializes and reference-counts InitAPI/ShutdownAPI. Pair them per
// chain so the last catalog releases the SDK without a static destructor.
class AwsSdk {
public:
    AwsSdk() {
        // CLP's readers share libcurl's global state through
        // `::clp::CurlGlobalInstance`, which serializes its initialization, so the
        // SDK holds an instance rather than initializing libcurl itself. Likewise,
        // OpenSSL >= 1.1 initializes itself, so the SDK shouldn't (de)initialize it
        // for the other libraries in the process.
        options_.httpOptions.initAndCleanupCurl = false;
        options_.cryptoOptions.initAndCleanupOpenSSL = false;
        // Only credentials use the SDK. CLP handles object transfers, so one
        // event loop suffices even when the host reports many more CPUs than the pod.
        options_.ioOptions.clientBootstrap_create_fn = [] {
            Aws::Crt::Io::EventLoopGroup loops{1};
            // Keep the SDK's default resolver limits and shutdown behavior.
            Aws::Crt::Io::DefaultHostResolver resolver{loops, 8, 30};
            auto bootstrap = Aws::MakeShared<Aws::Crt::Io::ClientBootstrap>(
                    "ClpS3Credentials",
                    loops,
                    resolver
            );
            bootstrap->EnableBlockingShutdown();
            return bootstrap;
        };
        Aws::InitAPI(options_);
    }

    ~AwsSdk() { Aws::ShutdownAPI(options_); }

    AwsSdk(AwsSdk const&) = delete;
    AwsSdk& operator=(AwsSdk const&) = delete;

private:
    // Declared first so that libcurl stays initialized until the SDK shuts down.
    ::clp::CurlGlobalInstance curl_;
    Aws::SDKOptions options_;
};

struct ProviderState {
    // Destroy the chain before shutting down the SDK.
    AwsSdk sdk;
    Aws::Auth::DefaultAWSCredentialsProviderChain chain;
    detail::SharedLookup sharedLookup;
};

Credentials lookup(ProviderState& state) {
    Aws::Auth::AWSCredentials credentials;
    try {
        credentials = state.chain.GetAWSCredentials();
    } catch (...) {
        // Provider diagnostics can contain sensitive request details.
        throw std::runtime_error("Failed to resolve AWS credentials for S3.");
    }
    if (credentials.GetAWSAccessKeyId().empty() || credentials.GetAWSSecretKey().empty()) {
        throw std::runtime_error("No complete AWS credentials available for S3.");
    }

    auto const& accessKeyId = credentials.GetAWSAccessKeyId();
    auto const& secretAccessKey = credentials.GetAWSSecretKey();
    auto const& sessionToken = credentials.GetSessionToken();
    Credentials result{
            .accessKeyId = std::string{accessKeyId.data(), accessKeyId.size()},
            .secretAccessKey = std::string{secretAccessKey.data(), secretAccessKey.size()},
            .sessionToken = std::string{sessionToken.data(), sessionToken.size()},
            .expiration = std::nullopt
    };
    // The SDK uses the latest representable time for credentials that don't
    // expire.
    if (auto const expiration = credentials.GetExpiration().UnderlyingTimestamp();
        std::chrono::system_clock::time_point::max() != expiration)
    {
        if (sessionToken.empty()) {
            throw std::runtime_error("Temporary AWS credentials lack a session token.");
        }
        result.expiration = expiration;
    }
    return result;
}
}  // namespace

CredentialsProvider makeDefaultCredentialsProvider() {
    try {
        return [state = std::make_shared<ProviderState>()] {
            auto result = state->sharedLookup.resolve([&state] { return lookup(*state); }).get();
            if (result.expiration && *result.expiration <= std::chrono::system_clock::now()) {
                throw std::runtime_error("AWS credentials for S3 have expired.");
            }
            return result;
        };
    } catch (...) {
        throw std::runtime_error("Failed to initialize the AWS credentials provider.");
    }
}
}  // namespace facebook::velox::connector::clp::s3
