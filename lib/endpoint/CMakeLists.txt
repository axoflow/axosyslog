set(ENDPOINT_HEADERS
    endpoint/endpoint.h
    endpoint/endpoint-registry.h
    endpoint/endpoint-control.h
    PARENT_SCOPE)

set(ENDPOINT_SOURCES
    endpoint/endpoint.c
    endpoint/endpoint-registry.c
    endpoint/endpoint-control.c
    PARENT_SCOPE)

add_test_subdirectory(tests)
