DISKQ_TEST_C_FLAGS = $(TEST_CFLAGS) -I$(top_srcdir)/modules/diskq
DISKQ_TEST_LD_FLAGS = $(TEST_LDFLAGS)
DISKQ_TEST_LD_ADD = $(TEST_LDADD) -dlpreopen $(top_builddir)/modules/diskq/libdisk-buffer.la -lm

modules_diskq_tests_TESTS = \
  modules/diskq/tests/test_diskq \
  modules/diskq/tests/test_diskq_full \
  modules/diskq/tests/test_diskq_truncate \
  modules/diskq/tests/test_reliable_backlog \
  modules/diskq/tests/test_qdisk \
  modules/diskq/tests/test_qdisk_crash \
  modules/diskq/tests/test_logqueue_disk \
  modules/diskq/tests/test_diskq_counters

check_PROGRAMS += ${modules_diskq_tests_TESTS}

EXTRA_DIST += modules/diskq/tests/CMakeLists.txt

modules_diskq_tests_test_diskq_CFLAGS = $(DISKQ_TEST_C_FLAGS)
if ENABLE_BUILTIN_MODULES
modules_diskq_tests_test_diskq_LDFLAGS = $(DISKQ_TEST_LD_FLAGS) \
	-Wl,--wrap=qdisk_get_next_filename
else
modules_diskq_tests_test_diskq_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
endif
modules_diskq_tests_test_diskq_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_diskq_SOURCES = \
	modules/diskq/tests/test_diskq.c \
	modules/diskq/tests/test_diskq_tools.h

modules_diskq_tests_test_diskq_full_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_diskq_full_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_diskq_full_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_diskq_full_SOURCES = \
	modules/diskq/tests/test_diskq_full.c \
	modules/diskq/tests/test_diskq_tools.h

modules_diskq_tests_test_reliable_backlog_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_reliable_backlog_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_reliable_backlog_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_reliable_backlog_SOURCES = \
	modules/diskq/tests/test_reliable_backlog.c \
	modules/diskq/tests/test_diskq_tools.h

modules_diskq_tests_test_diskq_truncate_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_diskq_truncate_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_diskq_truncate_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_diskq_truncate_SOURCES = \
	modules/diskq/tests/test_diskq_truncate.c \
	modules/diskq/tests/test_diskq_tools.h

modules_diskq_tests_test_qdisk_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_qdisk_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_qdisk_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_qdisk_SOURCES = \
	modules/diskq/tests/test_qdisk.c \
	modules/diskq/tests/test_diskq_tools.h

modules_diskq_tests_test_qdisk_crash_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_qdisk_crash_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_qdisk_crash_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_qdisk_crash_SOURCES = \
	modules/diskq/tests/test_qdisk_crash.c

modules_diskq_tests_test_logqueue_disk_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_logqueue_disk_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_logqueue_disk_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_logqueue_disk_SOURCES = \
	modules/diskq/tests/test_logqueue_disk.c \
	modules/diskq/tests/test_diskq_tools.h

modules_diskq_tests_test_diskq_counters_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_test_diskq_counters_LDFLAGS = $(DISKQ_TEST_LD_FLAGS)
modules_diskq_tests_test_diskq_counters_LDADD = $(DISKQ_TEST_LD_ADD)
modules_diskq_tests_test_diskq_counters_SOURCES = \
	modules/diskq/tests/test_diskq_counters.c \
	modules/diskq/tests/test_diskq_tools.h

if ENABLE_TESTING
# not a unit test: it is always built, but only check-qdisk-crash-files runs it
noinst_PROGRAMS += modules/diskq/tests/qdisk_crash_files

modules_diskq_tests_qdisk_crash_files_CFLAGS = $(DISKQ_TEST_C_FLAGS)
modules_diskq_tests_qdisk_crash_files_LDADD = \
	$(LIBSYSLOG_NG_DISK_BUFFER) \
	$(MODULE_DEPS_LIBS) \
	$(TOOL_DEPS_LIBS)
modules_diskq_tests_qdisk_crash_files_SOURCES = \
	modules/diskq/tests/qdisk_crash_files.c

QDISK_CRASH_FILES_DIR = modules/diskq/tests/qdisk-crash-files

check-qdisk-crash-files: modules/diskq/tests/qdisk_crash_files clean-qdisk-crash-files
	modules/diskq/tests/qdisk_crash_files $(QDISK_CRASH_FILES_DIR)

clean-qdisk-crash-files:
	rm -rf $(QDISK_CRASH_FILES_DIR)

CLEAN_HOOKS += clean-qdisk-crash-files

.PHONY: check-qdisk-crash-files clean-qdisk-crash-files
endif
