add_library(clp_connector_s3_auth STATIC
        Credentials.cpp
        ReaderFactory.cpp
)

target_include_directories(clp_connector_s3_auth PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(clp_connector_s3_auth PRIVATE aws-cpp-sdk-core clp_s::clp_dependencies)
