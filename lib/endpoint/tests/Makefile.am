lib_endpoint_tests_TESTS = \
	lib/endpoint/tests/test_endpoint \
	lib/endpoint/tests/test_endpoint_registry \
	lib/endpoint/tests/test_endpoint_threaded_probe

EXTRA_DIST += lib/endpoint/tests/CMakeLists.txt

check_PROGRAMS += ${lib_endpoint_tests_TESTS}

lib_endpoint_tests_test_endpoint_CFLAGS = $(TEST_CFLAGS)
lib_endpoint_tests_test_endpoint_LDADD = $(TEST_LDADD)

lib_endpoint_tests_test_endpoint_registry_CFLAGS = $(TEST_CFLAGS)
lib_endpoint_tests_test_endpoint_registry_LDADD = $(TEST_LDADD)

lib_endpoint_tests_test_endpoint_threaded_probe_CFLAGS = $(TEST_CFLAGS)
lib_endpoint_tests_test_endpoint_threaded_probe_LDADD = $(TEST_LDADD)
