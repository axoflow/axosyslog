#!/bin/bash
#
# Starts the container of a devshell.yml job from the devshell image of the
# checked out sources. The later run steps of the job run in it through
# devshell-exec.sh, which the job sets as its default shell.
#
# The arguments are extra options for docker run.

set -e

dbld/rules cache-image-devshell

# defaults.run.shell takes no expressions, so the wrapper must be on PATH.
sudo install -m 0755 .github/workflows/devshell-exec.sh /usr/local/bin/devshell-exec
env -0 > "${RUNNER_TEMP}/devshell-host-env"

mkdir -p "${RUNNER_TEMP}/devshell-home"
docker run --detach --name devshell "$@" \
  --volume "${GITHUB_WORKSPACE}:${GITHUB_WORKSPACE}" \
  --volume "${RUNNER_TEMP}:${RUNNER_TEMP}" \
  --volume /tmp:/tmp \
  --env HOME="${RUNNER_TEMP}/devshell-home" \
  --workdir "${GITHUB_WORKSPACE}" \
  --entrypoint sleep \
  ghcr.io/axoflow/axosyslog-dbld-devshell:latest infinity
docker exec devshell printenv PATH > "${RUNNER_TEMP}/devshell-path"
