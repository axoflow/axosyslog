lib_filterx_tests_TESTS		 =              \
		lib/filterx/tests/test_object_primitive	\
		lib/filterx/tests/test_object_message	\
		lib/filterx/tests/test_object_datetime	\
		lib/filterx/tests/test_object_dict	\
		lib/filterx/tests/test_object_tuple	\
		lib/filterx/tests/test_object_null	\
		lib/filterx/tests/test_object_string	\
		lib/filterx/tests/test_object_protobuf	\
		lib/filterx/tests/test_object_double	\
		lib/filterx/tests/test_object_boolean	\
		lib/filterx/tests/test_object_integer	\
		lib/filterx/tests/test_object_bytes	\
		lib/filterx/tests/test_object_cow	\
		lib/filterx/tests/test_filterx_expr	\
		lib/filterx/tests/test_filterx_plist	\
		lib/filterx/tests/test_expr_function	\
		lib/filterx/tests/test_expr_comparison \
		lib/filterx/tests/test_expr_condition \
		lib/filterx/tests/test_expr_atomic \
		lib/filterx/tests/test_named_body \
		lib/filterx/tests/test_expr_compound \
		lib/filterx/tests/test_expr_function \
		lib/filterx/tests/test_builtin_functions \
		lib/filterx/tests/test_type_registry \
		lib/filterx/tests/test_func_istype \
		lib/filterx/tests/test_func_unset_empties \
		lib/filterx/tests/test_expr_move \
		lib/filterx/tests/test_func_flatten \
		lib/filterx/tests/test_expr_regexp_search	\
		lib/filterx/tests/test_expr_regexp_subst	\
		lib/filterx/tests/test_expr_regexp	\
		lib/filterx/tests/test_expr_null_coalesce	\
		lib/filterx/tests/test_expr_isset	\
		lib/filterx/tests/test_expr_plus	\
		lib/filterx/tests/test_expr_plus \
		lib/filterx/tests/test_metrics_labels \
		lib/filterx/tests/test_object_filterx_metrics_labels \
		lib/filterx/tests/test_object_dict_interface \
		lib/filterx/tests/test_func_keys \
		lib/filterx/tests/test_func_format_json \
		lib/filterx/tests/test_scope \
		lib/filterx/tests/test_filterx_eval \
		lib/filterx/tests/test_filterx_continuation \
		lib/filterx/tests/test_func_uuid \
		lib/filterx/tests/test_func_random \
		lib/filterx/tests/test_func_digest \
		lib/filterx/tests/test_func_encode \
		lib/filterx/tests/test_func_str_utf8 \
		lib/filterx/tests/test_func_str_affix \
		lib/filterx/tests/test_func_str_strcasecmp \
		lib/filterx/tests/test_func_glob \
		lib/filterx/tests/test_object_subnet \
		lib/filterx/tests/test_object_ip \
		lib/filterx/tests/test_expr_arithmetic_operators \
		lib/filterx/tests/test_expr_membership \
		lib/filterx/tests/test_func_set_pri \
		lib/filterx/tests/test_func_timestamp \
		lib/filterx/tests/test_json_repr \
		lib/filterx/tests/test_access_path \
		lib/filterx/tests/test_type_inference \
		lib/filterx/tests/test_filterx_script \
		lib/filterx/tests/test_filterx_retain \
		lib/filterx/tests/test_filterx_allocator \
		lib/filterx/tests/test_func_aggregate

EXTRA_DIST += lib/filterx/tests/CMakeLists.txt
EXTRA_DIST += lib/filterx/tests/fuzz/CMakeLists.txt
EXTRA_DIST += lib/filterx/tests/fuzz/fuzz-literal.h

check_PROGRAMS				+= ${lib_filterx_tests_TESTS}

lib_filterx_tests_test_object_primitive_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_primitive_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_message_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_message_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_datetime_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_datetime_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_dict_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_dict_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_tuple_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_tuple_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_null_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_null_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_string_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_string_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_filterx_expr_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_expr_LDADD   = $(TEST_LDADD) $(PREOPEN_SYSLOGFORMAT) $(JSON_LIBS)

lib_filterx_tests_test_access_path_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_access_path_LDADD   = $(TEST_LDADD) $(PREOPEN_SYSLOGFORMAT) $(JSON_LIBS)

lib_filterx_tests_test_type_inference_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_type_inference_LDADD   = $(TEST_LDADD) $(PREOPEN_SYSLOGFORMAT) $(JSON_LIBS)

lib_filterx_tests_test_filterx_plist_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_plist_LDADD   = $(TEST_LDADD) $(PREOPEN_SYSLOGFORMAT) $(JSON_LIBS)

lib_filterx_tests_test_expr_comparison_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_comparison_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_condition_CFLAGS = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_condition_LDADD	 = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_atomic_CFLAGS = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_atomic_LDADD	 = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_named_body_CFLAGS = $(TEST_CFLAGS)
lib_filterx_tests_test_named_body_LDADD	 = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_compound_CFLAGS = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_compound_LDADD	 = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_builtin_functions_CFLAGS = $(TEST_CFLAGS)
lib_filterx_tests_test_builtin_functions_LDADD = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_bytes_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_bytes_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_cow_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_cow_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_protobuf_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_protobuf_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_boolean_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_boolean_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_integer_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_integer_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_double_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_double_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_type_registry_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_type_registry_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_istype_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_istype_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_unset_empties_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_unset_empties_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_move_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_move_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_flatten_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_flatten_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_function_CFLAGS	= $(TEST_CFLAGS)
lib_filterx_tests_test_expr_function_LDADD	= $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_regexp_search_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_regexp_search_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_regexp_subst_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_regexp_subst_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_regexp_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_regexp_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_null_coalesce_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_null_coalesce_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_isset_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_isset_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_plus_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_plus_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_metrics_labels_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_metrics_labels_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_filterx_metrics_labels_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_filterx_metrics_labels_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_dict_interface_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_dict_interface_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_keys_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_keys_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_scope_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_scope_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_format_json_CFLAGS	= $(TEST_CFLAGS)
lib_filterx_tests_test_func_format_json_LDADD	= $(TEST_LDADD)

lib_filterx_tests_test_filterx_eval_CFLAGS	= $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_eval_LDADD	= $(TEST_LDADD)

lib_filterx_tests_test_filterx_continuation_CFLAGS	= $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_continuation_LDADD	= $(TEST_LDADD)

lib_filterx_tests_test_func_uuid_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_uuid_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_random_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_random_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_digest_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_digest_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_encode_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_encode_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_str_utf8_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_str_utf8_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_str_affix_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_str_affix_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_str_strcasecmp_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_str_strcasecmp_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_glob_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_glob_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_subnet_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_subnet_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_object_ip_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_object_ip_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_arithmetic_operators_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_arithmetic_operators_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_expr_membership_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_expr_membership_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_set_pri_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_set_pri_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_timestamp_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_timestamp_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_json_repr_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_json_repr_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_func_aggregate_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_func_aggregate_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_filterx_retain_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_retain_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

lib_filterx_tests_test_filterx_allocator_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_allocator_LDADD   = $(TEST_LDADD)

lib_filterx_tests_test_filterx_script_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_test_filterx_script_LDADD   = $(TEST_LDADD) $(JSON_LIBS)

# Not check_PROGRAMS: the fuzzing engine supplies main(), and these
# must not run under `make check`.
if ENABLE_FUZZING
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_parse_json
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_regexp
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_decode
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_typecast
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_str
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_parse_xml
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_parse_cef
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_parse_kv
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_parse_csv
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_digest
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_strptime
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_repr
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_expr
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_message_value
noinst_PROGRAMS += lib/filterx/tests/fuzz/fuzz_format_csv

lib_filterx_tests_fuzz_fuzz_parse_json_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_parse_json_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_parse_json_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_regexp_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_regexp_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_regexp_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_decode_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_decode_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_decode_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_typecast_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_typecast_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_typecast_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_str_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_str_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_str_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_parse_xml_CFLAGS  = $(TEST_CFLAGS) -I$(top_srcdir)/modules/xml
lib_filterx_tests_fuzz_fuzz_parse_xml_LDFLAGS = $(LIB_FUZZING_ENGINE) \
	-dlpreopen $(top_builddir)/modules/xml/libxml.la
lib_filterx_tests_fuzz_fuzz_parse_xml_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)
EXTRA_lib_filterx_tests_fuzz_fuzz_parse_xml_DEPENDENCIES = $(top_builddir)/modules/xml/libxml.la

lib_filterx_tests_fuzz_fuzz_parse_cef_CFLAGS  = $(TEST_CFLAGS) -I$(top_srcdir)/modules/cef
lib_filterx_tests_fuzz_fuzz_parse_cef_LDFLAGS = $(LIB_FUZZING_ENGINE) \
	-dlpreopen $(top_builddir)/modules/cef/libcef.la
lib_filterx_tests_fuzz_fuzz_parse_cef_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)
EXTRA_lib_filterx_tests_fuzz_fuzz_parse_cef_DEPENDENCIES = $(top_builddir)/modules/cef/libcef.la

lib_filterx_tests_fuzz_fuzz_parse_kv_CFLAGS  = $(TEST_CFLAGS) -I$(top_srcdir)/modules/kvformat
lib_filterx_tests_fuzz_fuzz_parse_kv_LDFLAGS = $(LIB_FUZZING_ENGINE) \
	-dlpreopen $(top_builddir)/modules/kvformat/libkvformat.la
lib_filterx_tests_fuzz_fuzz_parse_kv_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)
EXTRA_lib_filterx_tests_fuzz_fuzz_parse_kv_DEPENDENCIES = $(top_builddir)/modules/kvformat/libkvformat.la

lib_filterx_tests_fuzz_fuzz_parse_csv_CFLAGS  = $(TEST_CFLAGS) -I$(top_srcdir)/modules/csvparser
lib_filterx_tests_fuzz_fuzz_parse_csv_LDFLAGS = $(LIB_FUZZING_ENGINE) \
	-dlpreopen $(top_builddir)/modules/csvparser/libcsvparser.la
lib_filterx_tests_fuzz_fuzz_parse_csv_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)
EXTRA_lib_filterx_tests_fuzz_fuzz_parse_csv_DEPENDENCIES = $(top_builddir)/modules/csvparser/libcsvparser.la

lib_filterx_tests_fuzz_fuzz_digest_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_digest_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_digest_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_strptime_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_strptime_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_strptime_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_repr_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_repr_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_repr_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_expr_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_expr_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_expr_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_message_value_CFLAGS  = $(TEST_CFLAGS)
lib_filterx_tests_fuzz_fuzz_message_value_LDFLAGS = $(LIB_FUZZING_ENGINE)
lib_filterx_tests_fuzz_fuzz_message_value_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)

lib_filterx_tests_fuzz_fuzz_format_csv_CFLAGS  = $(TEST_CFLAGS) -I$(top_srcdir)/modules/csvparser
lib_filterx_tests_fuzz_fuzz_format_csv_LDFLAGS = $(LIB_FUZZING_ENGINE) \
	-dlpreopen $(top_builddir)/modules/csvparser/libcsvparser.la
lib_filterx_tests_fuzz_fuzz_format_csv_LDADD   = $(top_builddir)/lib/libsyslog-ng.la $(TOOL_DEPS_LIBS) $(JSON_LIBS)
EXTRA_lib_filterx_tests_fuzz_fuzz_format_csv_DEPENDENCIES = $(top_builddir)/modules/csvparser/libcsvparser.la
endif
