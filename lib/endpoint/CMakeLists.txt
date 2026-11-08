set(ENDPOINT_HEADERS
    endpoint/endpoint.h
    PARENT_SCOPE)

set(ENDPOINT_SOURCES
    endpoint/endpoint.c
    PARENT_SCOPE)

add_test_subdirectory(tests)
