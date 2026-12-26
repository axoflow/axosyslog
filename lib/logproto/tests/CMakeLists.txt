set(TEST_LOGPROTO_SOURCES
  test_logproto.c
  test-server-options.c
  test-record-server.c
  test-text-server.c
  test-dgram-server.c
  test-framed-server.c
  test-auto-server.c
  test-indented-multiline-server.c
  test-regexp-multiline-server.c)

add_unit_test(LIBTEST CRITERION
  TARGET test_logproto
  SOURCES "${TEST_LOGPROTO_SOURCES}")

add_unit_test(CRITERION LIBTEST TARGET test_findeom)
add_unit_test(CRITERION LIBTEST TARGET test_text_client)
add_unit_test(CRITERION LIBTEST TARGET test_framed_client)
add_unit_test(CRITERION TARGET test_relay_header)
add_unit_test(CRITERION LIBTEST TARGET test_relay_stream)
add_unit_test(CRITERION LIBTEST TARGET test_relay_proto)
add_unit_test(CRITERION LIBTEST TARGET test_relay_dgram_server)
