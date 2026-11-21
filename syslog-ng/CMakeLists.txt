set(syslog_ng_bin_sources
    main.c)

add_executable(syslog-ng-bin ${syslog_ng_bin_sources})
SET_TARGET_PROPERTIES(syslog-ng-bin PROPERTIES OUTPUT_NAME syslog-ng)

link_directories(${CMAKE_CURRENT_BINARY_DIR}/lib/)
target_link_libraries(syslog-ng-bin syslog-ng)

# export the default jemalloc options (malloc_conf), see main.c
set(SYSLOG_NG_DYNLIST "-Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/syslog-ng.dynlist")
set(CMAKE_REQUIRED_LINK_OPTIONS ${SYSLOG_NG_DYNLIST})
check_c_source_compiles("const char *malloc_conf = \"\"; int main(void) { return 0; }" LINKER_SUPPORTS_DYNAMIC_LIST)
unset(CMAKE_REQUIRED_LINK_OPTIONS)
if (LINKER_SUPPORTS_DYNAMIC_LIST)
  target_link_options(syslog-ng-bin PRIVATE ${SYSLOG_NG_DYNLIST})
endif()

install(TARGETS syslog-ng-bin RUNTIME DESTINATION sbin)
