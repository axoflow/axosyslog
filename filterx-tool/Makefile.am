bin_PROGRAMS			+= filterx-tool/filterx-tool

filterx_tool_filterx_tool_SOURCES	= filterx-tool/filterx-tool.c

if ENABLE_BUILTIN_MODULES
nodist_filterx_tool_filterx_tool_SOURCES	= syslog-ng/builtin-modules.c

filterx_tool_filterx_tool_LDADD	= $(SYSLOGNG_BUILTIN_MODULES) lib/libsyslog-ng.la @SYSLOGNG_DEPS_LIBS@
filterx_tool_filterx_tool_DEPENDENCIES	= $(SYSLOGNG_BUILTIN_MODULES)
else
filterx_tool_filterx_tool_LDADD	= \
	$(MODULE_DEPS_LIBS) \
	$(TOOL_DEPS_LIBS)

EXTRA_filterx_tool_filterx_tool_DEPENDENCIES	= lib/libsyslog-ng.la
endif

filterx_tool_filterx_tool_LINK	= @SYSLOGNG_LINK@

EXTRA_DIST += filterx-tool/CMakeLists.txt
