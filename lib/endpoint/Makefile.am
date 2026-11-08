endpointincludedir = ${pkgincludedir}/endpoint

EXTRA_DIST += \
	lib/endpoint/CMakeLists.txt

endpointinclude_HEADERS = \
	lib/endpoint/endpoint.h \
	lib/endpoint/endpoint-registry.h \
	lib/endpoint/endpoint-control.h

endpoint_sources = \
	lib/endpoint/endpoint.c \
	lib/endpoint/endpoint-registry.c \
	lib/endpoint/endpoint-control.c

include lib/endpoint/tests/Makefile.am
