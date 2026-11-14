#!/usr/bin/env bash
# Configure and build the harness, then run the test suite.
#
# The build directory deliberately lives outside the source tree. On Windows the
# source sits on an NTFS volume reached through the 9p filesystem, where every
# compile and every link pays a round trip; building into the Linux filesystem
# turns a 20-second build into a 3-second one. It also keeps object files off
# the volume that gets backed up and handed in.
#
# Override with ATL_BUILD_DIR if you want the build next to the source.
set -euo pipefail

ATL_SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ATL_BUILD_DIR="${ATL_BUILD_DIR:-${HOME}/.cache/atl-build}"
ATL_BUILD_TYPE="${ATL_BUILD_TYPE:-Release}"

usage() {
    cat <<'USAGE'
usage: scripts/build.sh [options]

  --clean       remove the build directory first
  --sanitize    build with AddressSanitizer and UndefinedBehaviorSanitizer
  --debug       build at -O0 -g3 instead of Release
  --no-test     build only, do not run ctest
  -h, --help    this message

environment:
  ATL_BUILD_DIR   where to build (default ~/.cache/atl-build)
  ATL_BUILD_TYPE  CMake build type (default Release)
USAGE
}

clean=0
sanitize=OFF
run_tests=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --clean)    clean=1 ;;
        --sanitize) sanitize=ON ;;
        --debug)    ATL_BUILD_TYPE=Debug ;;
        --no-test)  run_tests=0 ;;
        -h|--help)  usage; exit 0 ;;
        *) echo "unknown option: $1" >&2; usage; exit 2 ;;
    esac
    shift
done

if [[ $clean -eq 1 ]]; then
    rm -rf "$ATL_BUILD_DIR"
fi

cmake -S "$ATL_SRC_DIR" -B "$ATL_BUILD_DIR" \
      -DCMAKE_BUILD_TYPE="$ATL_BUILD_TYPE" \
      -DATL_SANITIZE="$sanitize"

cmake --build "$ATL_BUILD_DIR" -j "$(nproc)"

if [[ $run_tests -eq 1 ]]; then
    ctest --test-dir "$ATL_BUILD_DIR" --output-on-failure
fi

echo
echo "build:   $ATL_BUILD_DIR ($ATL_BUILD_TYPE, sanitizers=$sanitize)"
