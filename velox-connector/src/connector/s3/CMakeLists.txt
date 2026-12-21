add_library(clp_connector_s3_auth STATIC
        Credentials.cpp
        ReaderFactory.cpp
)

target_include_directories(clp_connector_s3_auth PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(clp_connector_s3_auth PRIVATE aws-cpp-sdk-core clp_s::clp_dependencies)

if(CLP_PLUGIN_BUILD_TESTING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(clp-connector-s3-auth-tests tests/CredentialsTest.cpp)
    target_link_libraries(clp-connector-s3-auth-tests PRIVATE clp_connector_s3_auth GTest::gtest_main)
    add_test(
        NAME s3-credentials
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_credentials_tests.py
                $<TARGET_FILE:clp-connector-s3-auth-tests>
    )
    set_tests_properties(s3-credentials PROPERTIES TIMEOUT 60)
endif()
