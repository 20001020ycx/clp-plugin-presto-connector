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

#include "connector/search_lib/ClpS3AuthProviderBase.h"

#include <cstdlib>
#include <cstring>

#include "velox/common/base/Exceptions.h"

namespace facebook::velox::config {
class ConfigBase;
}  // namespace facebook::velox::config

namespace facebook::velox::connector::clp {
void ClpS3AuthProviderBase::setEnvironmentVariable(std::string_view key, std::string_view value) {
    int err{0};
    auto const keyStr = std::string(key);
    auto const* keyCStr = keyStr.c_str();
    auto const valueStr = std::string(value);
    auto const* valueCStr = valueStr.c_str();
#ifdef _WIN32
    // Windows version
    err = _putenv_s(keyCStr, valueCStr);
#elif defined(__unix__) || defined(__APPLE__)
    // Unix/macOS version
    err = setenv(keyCStr, valueCStr, 1);
#else
    VELOX_UNSUPPORTED("Unsupported OS");
#endif
    VELOX_CHECK_EQ(0, err);

    // Sanity check
    auto valueForCheck = std::getenv(keyCStr);
    VELOX_CHECK_EQ(0, std::strcmp(valueCStr, valueForCheck));
}

void ClpS3AuthProviderBase::unsetEnvironmentVariable(std::string_view key) {
    int err{0};
    auto const keyStr = std::string(key);
    auto const* keyCStr = keyStr.c_str();
#ifdef _WIN32
    // Windows version
    err = _putenv(fmt::format("{}=", keyCStr));
#elif defined(__unix__) || defined(__APPLE__)
    // Unix/macOS version
    err = unsetenv(keyCStr);
#else
    VELOX_UNSUPPORTED("Unsupported OS");
#endif
    VELOX_CHECK_EQ(0, err);

    // Sanity check
    auto valueForCheck = std::getenv(keyCStr);
    VELOX_CHECK_NULL(valueForCheck);
}
}  // namespace facebook::velox::connector::clp
