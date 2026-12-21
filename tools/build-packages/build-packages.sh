#!/usr/bin/env bash

# User-facing entry point for packaging. Resolves the build-env image, then runs
# internal/container/build-artifacts.sh inside it.
#
# Requires: docker (with buildx), git, and sha256sum or shasum.

set -o errexit
set -o nounset
set -o pipefail

src="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." &>/dev/null && pwd)"
# shellcheck source=tools/build-packages/internal/build-cache/host.sh
source "${src}/tools/build-packages/internal/build-cache/host.sh"
# shellcheck source=tools/build-packages/internal/ca-trust/host.sh
source "${src}/tools/build-packages/internal/ca-trust/host.sh"

show_help() {
    cat <<'EOF'
Usage: ./tools/build-packages/build-packages.sh [OPTIONS]

User-facing entry point for packaging. Resolves the build-env image, then runs
internal/container/build-artifacts.sh inside it.

Options are forwarded to internal/container/build-artifacts.sh:
  --output DIR      Output directory for built packages (default: ./packages)
  --version VER     Override package version
                     (default: derived from presto-connector/pom.xml)
                     VER must start with a digit and use [0-9A-Za-z.+~-]
  --with-ca-certs   Propagate the host's CA trust (PEM bundle + a generated
                     Java PKCS#12 trust store) into the build container, for
                     builds behind a corporate TLS gateway. Uses SSL_CERT_FILE
                     when set, else searches common Linux CA-bundle locations.
                     Off by default.
  --help            Show this help

See tools/build-packages/README.md for details.
EOF
}

# Resolve the output directory on the host before copying completed artifacts
# into it. Other arguments are forwarded unchanged to build-artifacts.sh.
output_dir="${src}/packages"
with_ca_certs=0
build_args=()
while [[ $# -gt 0 ]]; do
    case $1 in
        --output)
            [[ -n "${2:-}" ]] || { echo >&2 "ERROR: --output requires a value"; exit 1; }
            output_dir="$2"
            shift 2
            ;;
        --with-ca-certs)
            with_ca_certs=1
            shift
            ;;
        --help)
            show_help
            exit 0
            ;;
        *)
            build_args+=("$1")
            shift
            ;;
    esac
done

# Run the wrapper as the intended artifact owner. Using sudo would make the
# staging directories and copied artifacts root-owned.
if (( EUID == 0 )) && [[ -n "${SUDO_USER:-}" ]]; then
    echo >&2 "ERROR: build-packages.sh must run as a non-root user; do not invoke it with sudo."
    exit 1
fi

if [[ "${output_dir}" != /* ]]; then
    output_dir="${src}/${output_dir}"
fi
mkdir -p "${output_dir}"
output_dir="$(cd "${output_dir}" && pwd)"

# Initialize submodules on the host so the source tree is complete before it is
# bind-mounted into the build container.
echo "==> Initializing submodules..."
git -C "${src}" submodule update --init --recursive

echo "==> Resolving build-env image..."
image=$("${src}/tools/build-packages/build-dependency-image.sh")
# FetchContent build state is compatible only with the image inputs identified
# by this hash.
image_hash="${image##*:env-}"
if [[ "${image_hash}" == "${image}" ]]; then
    echo >&2 "ERROR: build-env image lacks an env-<hash> tag: ${image}"
    exit 1
fi

# Keep container output in temporary staging, then copy it to the requested
# directory after the build succeeds. Staging sits under the source tree because
# a containerized runner's Docker daemon cannot bind-mount the job's own /tmp.
mkdir -p "${src}/.cache"
stage_dir=$(mktemp -d "${src}/.cache/stage.XXXXXXXX")
trap 'rm -rf "${stage_dir}"' EXIT
artifact_stage="${stage_dir}/artifacts"
mkdir -p "${artifact_stage}"
prepare_build_cache "${src}/.cache" "${image_hash}"

# Stage and mount the host CA bundle only when --with-ca-certs is passed (most
# builds aren't behind a corporate TLS gateway). Mounted writable so
# container.sh can write the generated Java PKCS#12 trust store back into the
# same directory; cleaned up with stage_dir, never persisted or retained by
# docker commit.
trust_mount_args=()
if (( with_ca_certs )); then
    readonly TRUST_STAGE="${stage_dir}/trust"
    echo "==> Staging temporary container CA trust bundle..."
    stage_host_ca_bundle "${TRUST_STAGE}"
    if [[ ! -f "${TRUST_STAGE}/ca-bundle.pem" \
            || ! -r "${TRUST_STAGE}/ca-bundle.pem" \
            || ! -s "${TRUST_STAGE}/ca-bundle.pem" ]]; then
        echo >&2 "ERROR: --with-ca-certs did not produce a usable host CA bundle"
        exit 1
    fi
    trust_mount_args=(
        --mount "type=bind,src=${TRUST_STAGE},dst=${CA_TRUST_CONTAINER_DIR}"
        --env "CA_TRUST_DIR=${CA_TRUST_CONTAINER_DIR}"
        --env "CA_TRUST_JVM=1"
    )
fi

host_uid=$(id -u)
host_gid=$(id -g)

# Run as the host user so staged files and artifacts aren't root-owned. Bind the
# repo at a stable /repo path so cached CMake state doesn't embed the host
# checkout path. The --env flags below wire the build cache and point HOME /
# TASK_TEMP_DIR at disposable in-container scratch (the non-root user can't
# write to the image's defaults); build-artifacts.sh activates that setup only
# when BUILD_CACHE_DIR is present, so CI (which calls it directly) is unaffected.
# trust_mount_args (built above) adds the CA trust mount and CA_TRUST_DIR env
# var when --with-ca-certs was passed. CPU_TARGET / ARM_BUILD_TARGET forward the
# worker's target-CPU flag selection (see "Target-CPU flags" in README.md) into
# the container when set on the host.
echo "==> Running internal/container/build-artifacts.sh inside ${image}..."
docker run --rm \
    --user "${host_uid}:${host_gid}" \
    --mount "type=bind,src=${src},dst=/repo" \
    --mount "type=bind,src=${artifact_stage},dst=/output" \
    ${trust_mount_args[@]+"${trust_mount_args[@]}"} \
    --env "BUILD_CACHE_KEY=${image_hash}" \
    --env "BUILD_CACHE_DIR=/repo/.cache" \
    --env "CLP_PLUGIN_BUILD_DIR=/repo/.cache/build/${image_hash}" \
    --env "HOME=/tmp/clp-plugin-presto-connector-home" \
    --env "TASK_TEMP_DIR=/tmp/clp-plugin-presto-connector-task" \
    --env MAVEN_OPTS \
    --env CLP_PLUGIN_RUN_TESTS \
    --env CPU_TARGET \
    --env ARM_BUILD_TARGET \
    -w /repo \
    "${image}" \
    bash /repo/tools/build-packages/internal/container/build-artifacts.sh \
    --output /output ${build_args[@]+"${build_args[@]}"}

echo "==> Copying package artifacts to ${output_dir}..."
# Fail clearly when the build produced no artifacts, instead of passing a
# literal '*' to cp (which happens when the glob has no matches).
if ! compgen -G "${artifact_stage}/*" > /dev/null; then
    echo >&2 "ERROR: no package artifacts were produced under ${artifact_stage}"
    exit 1
fi
cp -f "${artifact_stage}"/* "${output_dir}/"

# Build the busybox installer image as a fourth distribution channel, from the tarball this
# run just produced. Source from artifact_stage (this run's fresh staging) rather than
# output_dir, which may hold tarballs from earlier or other-arch builds.
echo "==> Building busybox installer image..."
shopt -s nullglob
tarballs=("${artifact_stage}"/*.tar.gz)
shopt -u nullglob
if (( ${#tarballs[@]} != 1 )); then
    echo >&2 "ERROR: expected exactly one .tar.gz in staging, found ${#tarballs[@]}"
    exit 1
fi
"${src}/tools/build-packages/build-installer-init-image.sh" --tarball "${tarballs[0]}" --load
