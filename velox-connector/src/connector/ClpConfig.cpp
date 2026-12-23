/*
 * Copyright (c) Facebook, Inc. and its affiliates.
 *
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

#include "connector/ClpConfig.h"

#include <optional>
#include <utility>

#include "velox/common/base/Exceptions.h"
#include "velox/common/config/Config.h"
#include <boost/algorithm/string.hpp>

#include "connector/s3/ReaderFactory.h"

namespace facebook::velox::connector::clp {
namespace {
constexpr auto kEndPoint = "clp.s3-end-point";
constexpr auto kBucket = "clp.s3-bucket";
constexpr auto kAccessKeyId = "clp.s3-access-key-id";
constexpr auto kSecretAccessKey = "clp.s3-secret-access-key";
constexpr auto kSessionToken = "clp.s3-session-token";

s3::CredentialsProvider makeCredentialsProvider(config::ConfigBase const& config) {
    auto const provider = boost::algorithm::to_upper_copy(
            config.get<std::string>(ClpConfig::kAuthProvider, "")
    );
    if (provider == "DEFAULT") {
        for (auto const* key : {kAccessKeyId, kSecretAccessKey, kSessionToken}) {
            VELOX_USER_CHECK(
                    !config.valueExists(key),
                    "{} cannot be set with clp.s3-auth-provider=default.",
                    key
            );
        }
        return s3::makeDefaultCredentialsProvider();
    }
    VELOX_USER_CHECK(
            provider == "CLP_PACKAGE",
            "clp.s3-auth-provider must be clp_package or default."
    );
    s3::Credentials credentials{
            .accessKeyId = config.get<std::string>(kAccessKeyId, ""),
            .secretAccessKey = config.get<std::string>(kSecretAccessKey, ""),
            .sessionToken = config.get<std::string>(kSessionToken, ""),
            .expiration = std::nullopt
    };
    VELOX_USER_CHECK(!credentials.accessKeyId.empty(), "{} cannot be empty", kAccessKeyId);
    VELOX_USER_CHECK(!credentials.secretAccessKey.empty(), "{} cannot be empty", kSecretAccessKey);
    return [credentials = std::move(credentials)] { return credentials; };
}
}  // namespace

ClpConfig::ClpConfig(std::shared_ptr<config::ConfigBase const> config)
        : config_(std::move(config)) {
    VELOX_CHECK_NOT_NULL(config_, "Config is null for CLP initialization");
    auto const storage
            = boost::algorithm::to_upper_copy(config_->get<std::string>(kStorageType, "FS"));
    if (storage == "FS") {
        return;
    }
    VELOX_USER_CHECK(storage == "S3", "Unsupported storage type: {}.", storage);
    auto endPoint = config_->get<std::string>(kEndPoint, "");
    VELOX_USER_CHECK(!endPoint.empty(), "{} cannot be empty", kEndPoint);
    s3ReaderFactory_ = std::make_shared<s3::ReaderFactory const>(s3::ReaderFactory{
            .endPoint = std::move(endPoint),
            .bucket = config_->get<std::string>(kBucket, ""),
            .credentialsProvider = makeCredentialsProvider(*config_)
    });
}
}  // namespace facebook::velox::connector::clp
