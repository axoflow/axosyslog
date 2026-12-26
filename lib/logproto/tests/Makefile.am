lib_logproto_tests_TESTS		 = \
	lib/logproto/tests/test_logproto   \
	lib/logproto/tests/test_findeom    \
	lib/logproto/tests/test_text_client \
	lib/logproto/tests/test_framed_client \
	lib/logproto/tests/test_relay_header \
	lib/logproto/tests/test_relay_stream \
	lib/logproto/tests/test_relay_proto \
	lib/logproto/tests/test_relay_dgram_server

EXTRA_DIST += lib/logproto/tests/CMakeLists.txt

check_PROGRAMS				+= ${lib_logproto_tests_TESTS}

lib_logproto_tests_test_logproto_CFLAGS  = $(TEST_CFLAGS) \
	-I${top_srcdir}/lib/logproto/tests
lib_logproto_tests_test_logproto_LDADD	 = $(TEST_LDADD) \
	$(PREOPEN_SYSLOGFORMAT)
lib_logproto_tests_test_logproto_SOURCES = 			\
	lib/logproto/tests/test_logproto.c 			\
	lib/logproto/tests/test-server-options.c		\
	lib/logproto/tests/test-record-server.c			\
	lib/logproto/tests/test-text-server.c			\
	lib/logproto/tests/test-dgram-server.c			\
	lib/logproto/tests/test-framed-server.c			\
	lib/logproto/tests/test-auto-server.c			\
	lib/logproto/tests/test-indented-multiline-server.c	\
	lib/logproto/tests/test-regexp-multiline-server.c

lib_logproto_tests_test_findeom_CFLAGS	= \
	$(TEST_CFLAGS) \
	-I${top_srcdir}/libtest
lib_logproto_tests_test_findeom_LDADD	= \
	${top_builddir}/lib/libsyslog-ng.la \
	${top_builddir}/libtest/libsyslog-ng-test.a \
	$(TEST_LDADD)
lib_logproto_tests_test_findeom_SOURCES = \
	lib/logproto/tests/test_findeom.c

lib_logproto_tests_test_text_client_CFLAGS	= \
	$(TEST_CFLAGS) \
	-I${top_srcdir}/libtest
lib_logproto_tests_test_text_client_LDADD	= \
	${top_builddir}/lib/libsyslog-ng.la \
	${top_builddir}/libtest/libsyslog-ng-test.a \
	$(TEST_LDADD)
lib_logproto_tests_test_text_client_SOURCES = \
	lib/logproto/tests/test_text_client.c

lib_logproto_tests_test_framed_client_CFLAGS	= \
	$(TEST_CFLAGS) \
	-I${top_srcdir}/libtest
lib_logproto_tests_test_framed_client_LDADD	= \
	${top_builddir}/lib/libsyslog-ng.la \
	${top_builddir}/libtest/libsyslog-ng-test.a \
	$(TEST_LDADD)
lib_logproto_tests_test_framed_client_SOURCES = \
	lib/logproto/tests/test_framed_client.c

lib_logproto_tests_test_relay_header_CFLAGS	= $(TEST_CFLAGS)
lib_logproto_tests_test_relay_header_LDADD	= $(TEST_LDADD)
lib_logproto_tests_test_relay_header_SOURCES = \
	lib/logproto/tests/test_relay_header.c

lib_logproto_tests_test_relay_stream_CFLAGS	= $(TEST_CFLAGS)
lib_logproto_tests_test_relay_stream_LDADD	= $(TEST_LDADD)
lib_logproto_tests_test_relay_stream_SOURCES = \
	lib/logproto/tests/test_relay_stream.c

lib_logproto_tests_test_relay_proto_CFLAGS	= $(TEST_CFLAGS)
lib_logproto_tests_test_relay_proto_LDADD	= $(TEST_LDADD)
lib_logproto_tests_test_relay_proto_SOURCES = \
	lib/logproto/tests/test_relay_proto.c

lib_logproto_tests_test_relay_dgram_server_CFLAGS	= $(TEST_CFLAGS)
lib_logproto_tests_test_relay_dgram_server_LDADD	= $(TEST_LDADD)
lib_logproto_tests_test_relay_dgram_server_SOURCES = \
	lib/logproto/tests/test_relay_dgram_server.c
