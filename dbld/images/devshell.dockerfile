ARG CONTAINER_REGISTRY
FROM $CONTAINER_REGISTRY/axosyslog-dbld-ubuntu-resolute:latest

ARG ARG_IMAGE_PLATFORM
ARG COMMIT
ENV IMAGE_PLATFORM=${ARG_IMAGE_PLATFORM}
LABEL COMMIT=${COMMIT}


RUN /dbld/builddeps enable_dbgsyms
RUN /dbld/builddeps install_perf

RUN /dbld/builddeps install_apt_packages
RUN /dbld/builddeps install_clickhouse_server_for_light

# the Ubuntu base has OpenJDK, and a --monolithic build links libjvm.so directly
RUN /dbld/builddeps set_jvm_paths
