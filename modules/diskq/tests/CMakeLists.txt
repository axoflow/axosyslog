add_unit_test(CRITERION LIBTEST TARGET test_diskq DEPENDS pthread disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_diskq_full DEPENDS disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_reliable_backlog DEPENDS disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_diskq_truncate DEPENDS m disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_qdisk DEPENDS disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_qdisk_crash DEPENDS disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_logqueue_disk DEPENDS disk-buffer)
add_unit_test(CRITERION LIBTEST TARGET test_diskq_counters DEPENDS disk-buffer)

# not a unit test: it is always built, but only check-qdisk-crash-files runs it
add_executable(qdisk_crash_files qdisk_crash_files.c)
target_compile_definitions(qdisk_crash_files PRIVATE TOP_SRCDIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(qdisk_crash_files PRIVATE m eventlog syslog-ng-disk-buffer)

set(QDISK_CRASH_FILES_DIR ${CMAKE_CURRENT_BINARY_DIR}/qdisk-crash-files)
add_custom_target(check-qdisk-crash-files
  COMMAND ${CMAKE_COMMAND} -E remove_directory ${QDISK_CRASH_FILES_DIR}
  COMMAND qdisk_crash_files ${QDISK_CRASH_FILES_DIR})
