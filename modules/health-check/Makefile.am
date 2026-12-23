module_LTLIBRARIES				+= modules/health-check/libhealth-check.la
modules_health_check_libhealth_check_la_SOURCES	=	\
	modules/health-check/health-check-grammar.y		\
	modules/health-check/health-check-parser.c		\
	modules/health-check/health-check-parser.h		\
	modules/health-check/health-check-plugin.c		\
	modules/health-check/health-check-driver-plugin.c	\
	modules/health-check/health-check-driver-plugin.h	\
	modules/health-check/health-check.c			\
	modules/health-check/health-check.h			\
	modules/health-check/tcp-connect-probe.c		\
	modules/health-check/tcp-connect-probe.h

modules_health_check_libhealth_check_la_CPPFLAGS	=	\
	$(AM_CPPFLAGS)					\
	-I$(top_srcdir)/modules/health-check		\
	-I$(top_builddir)/modules/health-check
modules_health_check_libhealth_check_la_LIBADD	= $(MODULE_DEPS_LIBS)
modules_health_check_libhealth_check_la_LDFLAGS	= $(MODULE_LDFLAGS)
EXTRA_modules_health_check_libhealth_check_la_DEPENDENCIES = $(MODULE_DEPS_LIBS)

BUILT_SOURCES					+=	\
	modules/health-check/health-check-grammar.y		\
	modules/health-check/health-check-grammar.c		\
	modules/health-check/health-check-grammar.h
EXTRA_DIST					+=	\
	modules/health-check/health-check-grammar.ym	\
	modules/health-check/CMakeLists.txt

modules/health-check modules/health-check/ mod-health-check: modules/health-check/libhealth-check.la
.PHONY: modules/health-check/ mod-health-check

include modules/health-check/tests/Makefile.am
