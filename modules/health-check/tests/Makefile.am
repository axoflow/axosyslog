modules_health_check_tests_TESTS		=	\
	modules/health-check/tests/test_health_check

check_PROGRAMS					+=	\
	${modules_health_check_tests_TESTS}

EXTRA_DIST += modules/health-check/tests/CMakeLists.txt

modules_health_check_tests_test_health_check_CFLAGS	=	\
	$(TEST_CFLAGS) \
	-I$(top_srcdir)/modules/health-check
modules_health_check_tests_test_health_check_LDADD	=	\
	$(TEST_LDADD)					\
	-dlpreopen $(top_builddir)/modules/health-check/libhealth-check.la
