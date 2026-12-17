if ENABLE_MQTT

modules_mqtt_tests_TESTS		= \
	modules/mqtt/tests/test_mqtt_source

check_PROGRAMS				+= ${modules_mqtt_tests_TESTS}

modules_mqtt_tests_test_mqtt_source_SOURCES = \
	modules/mqtt/tests/test_mqtt_source.c

EXTRA_modules_mqtt_tests_test_mqtt_source_DEPENDENCIES = \
        $(top_builddir)/modules/mqtt/libmqtt.la

modules_mqtt_tests_test_mqtt_source_CFLAGS	= $(TEST_CFLAGS) \
	-I$(top_srcdir)/modules/mqtt/source \
	-I$(top_srcdir)/modules/mqtt \
	$(LIBPAHO_MQTT_CFLAGS)

modules_mqtt_tests_test_mqtt_source_LDADD	= $(TEST_LDADD) $(LIBPAHO_MQTT_LIBS)

modules_mqtt_tests_test_mqtt_source_LDFLAGS	= \
	-dlpreopen $(top_builddir)/modules/mqtt/libmqtt.la

endif

EXTRA_DIST += \
	modules/mqtt/tests/CMakeLists.txt
