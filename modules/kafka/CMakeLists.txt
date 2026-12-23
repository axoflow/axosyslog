if (NOT DEFINED ENABLE_KAFKA OR ENABLE_KAFKA)
  find_package(rdkafka 1.1.0)
endif ()

module_switch (ENABLE_KAFKA "Enable kafka module" RDKAFKA_FOUND)

if (ENABLE_KAFKA AND NOT RDKAFKA_FOUND)
  message (FATAL_ERROR "Kafka enabled but no librdkafka found")
endif ()

if (NOT ENABLE_KAFKA)
  return()
endif()

set(CMAKE_REQUIRED_INCLUDES ${RDKAFKA_INCLUDE_DIR})
set(CMAKE_REQUIRED_LIBRARIES ${RDKAFKA_LIBRARY})

check_symbol_exists(rd_kafka_init_transactions "librdkafka/rdkafka.h" SYSLOG_NG_HAVE_RD_KAFKA_INIT_TRANSACTIONS)
check_symbol_exists(rd_kafka_seek_partitions "librdkafka/rdkafka.h" SYSLOG_NG_HAVE_RD_KAFKA_SEEK_PARTITIONS)
check_symbol_exists(rd_kafka_queue_yield "librdkafka/rdkafka.h" SYSLOG_NG_HAVE_RD_KAFKA_QUEUE_YIELD)

set(KAFKA_SOURCES
  kafka-parser.c
  kafka-parser.h
  kafka-dest-driver.h
  kafka-dest-driver.c
  kafka-dest-worker.h
  kafka-dest-worker.c
  kafka-source-driver.h
  kafka-source-driver.c
  kafka-source-worker.h
  kafka-source-worker.c
  kafka-source-persist.h
  kafka-source-persist.c
  kafka-props.h
  kafka-props.c
  kafka-internal.h
  kafka-internal.c
  kafka-topic-parts.h
  kafka-topic-parts.c
  kafka-health-check-probe.h
  kafka-health-check-probe.c
  kafka-plugin.c
)

add_module(
  TARGET kafka
  GRAMMAR kafka-grammar
  DEPENDS rdkafka
  SOURCES ${KAFKA_SOURCES}
)

add_test_subdirectory(tests)
