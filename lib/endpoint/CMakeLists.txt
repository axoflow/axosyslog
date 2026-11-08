set(ENDPOINT_HEADERS
    endpoint/endpoint.h
    endpoint/endpoint-registry.h
    PARENT_SCOPE)

set(ENDPOINT_SOURCES
    endpoint/endpoint.c
    endpoint/endpoint-registry.c
    PARENT_SCOPE)

add_test_subdirectory(tests)
