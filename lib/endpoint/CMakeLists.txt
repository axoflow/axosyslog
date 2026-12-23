set(ENDPOINT_HEADERS
    endpoint/endpoint.h
    endpoint/endpoint-registry.h
    endpoint/endpoint-control.h
    endpoint/endpoint-probe.h
    endpoint/endpoint-threaded-probe.h
    PARENT_SCOPE)

set(ENDPOINT_SOURCES
    endpoint/endpoint.c
    endpoint/endpoint-registry.c
    endpoint/endpoint-control.c
    endpoint/endpoint-probe.c
    endpoint/endpoint-threaded-probe.c
    PARENT_SCOPE)

add_test_subdirectory(tests)
