export abs_top_srcdir

EXTRA_DIST += \
	tests/light/CMakeLists.txt \
	tests/light/Makefile.am \
	tests/light/docker \
	tests/light/pytest.ini \
	tests/light/shared_files \
	tests/light/tox.ini

include tests/light/functional_tests/Makefile.am
include tests/light/src/axosyslog_light/Makefile.am


if HAVE_POETRY
TS := $(shell date +"%Y-%m-%d-%H-%M-%S-%6N")

PYTEST_SUBDIR ?=
PYTEST_VERBOSE ?= false
PYTEST_OPTS ?=
PYTEST_WORKERS ?= -n auto

LIGHT_CLICKHOUSE_IMAGE ?= clickhouse/clickhouse-server:latest
LIGHT_MQTT_IMAGE ?= eclipse-mosquitto:latest
LIGHT_SNMPTRAPD_IMAGE ?= axosyslog-light-snmptrapd:latest

LIGHT_SRC_DIR=$(abs_top_srcdir)/tests/light
LIGHT_POETRY_CMD=$(POETRY) -C $(LIGHT_SRC_DIR)
LIGHT_PYTHON_CMD=$(LIGHT_POETRY_CMD) run python
LIGHT_PYTEST_CMD=$(LIGHT_PYTHON_CMD) -m pytest --showlocals --verbosity=3

light-venv:
	@$(LIGHT_POETRY_CMD) install

light-third-party-deps:
	docker build -t $(LIGHT_SNMPTRAPD_IMAGE) -f $(LIGHT_SRC_DIR)/docker/snmptrapd.dockerfile $(LIGHT_SRC_DIR)/docker
	docker pull $(LIGHT_CLICKHOUSE_IMAGE)
	docker pull $(LIGHT_MQTT_IMAGE)
	$(prefix)/bin/syslog-ng-update-virtualenv -y

light-self-check pytest-self-check: light-venv
	@$(LIGHT_PYTEST_CMD) $(LIGHT_SRC_DIR)/src/axosyslog_light

light-check pytest-check: light-venv
	exit_code=0; \
	LSAN_OPTIONS="suppressions=$(abs_top_srcdir)/tests/axosyslog-lsan.supp" $(LIGHT_PYTEST_CMD) -o log_cli=$(PYTEST_VERBOSE) $(LIGHT_SRC_DIR)/functional_tests/$(PYTEST_SUBDIR) $(PYTEST_WORKERS) --reports reports/$(TS)/ $(PYTEST_OPTS) -m "not timing" --installdir=${prefix} --show-capture=no || exit_code=1; \
	LSAN_OPTIONS="suppressions=$(abs_top_srcdir)/tests/axosyslog-lsan.supp" $(LIGHT_PYTEST_CMD) -o log_cli=$(PYTEST_VERBOSE) $(LIGHT_SRC_DIR)/functional_tests/$(PYTEST_SUBDIR) --reports reports/$(TS)/ $(PYTEST_OPTS) -m timing -n0 --installdir=${prefix} --show-capture=no || exit_code=1; \
	exit $$exit_code

light-valgrind-check pytest-valgrind-check: light-venv
	$(LIGHT_PYTEST_CMD) -o log_cli=$(PYTEST_VERBOSE) $(LIGHT_SRC_DIR)/functional_tests/$(PYTEST_SUBDIR) $(PYTEST_OPTS) --installdir=${prefix} --show-capture=no --run-under=valgrind

light-linters pytest-linters: light-venv
	find $(abs_top_srcdir)/tests/light/ -name "*.py" \
		-not -path "*reports*" \
		-not -path "*tox*" \
		-print0 | xargs -0 \
		$(LIGHT_PYTHON_CMD) -m pre_commit run --show-diff-on-failure --config=$(LIGHT_SRC_DIR)/.pre-commit-config.yaml --files

else

light-venv light-third-party-deps light-self-check pytest-self-check light-check pytest-check light-linters pytest-linters:
	@echo "Poetry is missing, cannot execute E2E tests."
	@exit 1

endif


.PHONY: light-venv light-third-party-deps light-self-check light-check light-linters pytest-self-check pytest-check pytest-linters
