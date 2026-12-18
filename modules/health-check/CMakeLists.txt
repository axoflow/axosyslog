module_switch(ENABLE_HEALTH_CHECK "Enable health-check module")

if (NOT ENABLE_HEALTH_CHECK)
  return()
endif()

set(HEALTH_CHECK_SOURCES
    health-check.c
    health-check.h
    health-check-driver-plugin.c
    health-check-driver-plugin.h
    health-check-parser.c
    health-check-parser.h
    health-check-plugin.c
    tcp-connect-probe.c
    tcp-connect-probe.h
)

add_module(
  TARGET health-check
  GRAMMAR health-check-grammar
  INCLUDES ${PROJECT_SOURCE_DIR}
  SOURCES ${HEALTH_CHECK_SOURCES}
)

add_test_subdirectory(tests)
