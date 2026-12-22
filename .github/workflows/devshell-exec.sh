#!/bin/bash
#
# Runs a step of a devshell.yml job in the container that devshell-start.sh
# started. The arguments are the shell command line of the step.
#
# Like in a job container, the step gets the GITHUB_* variables, the ones
# the workflow sets and the GITHUB_PATH entries, but not the environment of
# the runner host.

declare -A host_env
while IFS= read -r -d '' var; do
  host_env[${var%%=*}]=${var#*=}
done < "${RUNNER_TEMP}/devshell-host-env"

env_args=()
for name in $(compgen -e); do
  case "${name}" in
    GITHUB_*|RUNNER_*|CI)
      ;;
    PATH|PWD|OLDPWD|SHLVL|_)
      continue
      ;;
    *)
      if [ "${host_env[${name}]+set}" ] && [ "${host_env[${name}]}" = "${!name}" ]; then
        continue
      fi
      ;;
  esac
  env_args+=(--env "${name}")
done
env_args+=(--env "PATH=${PATH%"${host_env[PATH]}"}$(< "${RUNNER_TEMP}/devshell-path")")

exec docker exec --workdir "${PWD}" "${env_args[@]}" devshell "$@"
