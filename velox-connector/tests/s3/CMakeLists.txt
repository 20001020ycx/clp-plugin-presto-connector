FetchContent_Declare(
    googletest
    GIT_REPOSITORY "https://github.com/google/googletest.git"
    GIT_TAG "v1.17.0"
)
set(INSTALL_GTEST OFF CACHE BOOL "Install googletest")
FetchContent_MakeAvailable(googletest)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(clp-connector-s3-auth-tests CredentialsTest.cpp)
target_link_libraries(clp-connector-s3-auth-tests PRIVATE clp_connector_s3_auth GTest::gtest_main)
add_test(
    NAME s3-credentials
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_credentials_tests.py
            $<TARGET_FILE:clp-connector-s3-auth-tests>
)
set_tests_properties(s3-credentials PROPERTIES TIMEOUT 60)
