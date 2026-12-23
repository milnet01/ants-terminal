#!/usr/bin/env bash
# ANTS-7965 — build and test with the openSUSE package flags, as the OBS
# build does: rpm's %{optflags} with link-time optimisation. A test that fails
# only under them would otherwise first fail on OBS, mid-release. Run by
# tools/ci-parity.sh --distro, which packaging/release.sh calls; not by the
# push hook. Builds in build-distro/.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."

if ! command -v rpm >/dev/null 2>&1; then
    echo "distro-guard: no rpm, so no package flags to build with" >&2
    exit 1
fi
flags="$(rpm --eval '%{optflags} %{?_lto_cflags}')"
# `auto` gives each link a thread per core; cap it, as links run beside compiles.
flags="${flags//-flto=auto/-flto=4}"

# The build type and tests switch of packaging/opensuse/ants-terminal.spec,
# and the linker flags its %cmake macro passes.
# Progress for `quiet-machine queue`; does nothing outside a queued run or
# without that tool.
tasks() { ! command -v quiet-machine >/dev/null 2>&1 || quiet-machine tasks "$@" || true; }

tasks 3
cmake -S . -B build-distro -G Ninja -DCMAKE_BUILD_TYPE=Release -DANTS_TESTS=ON \
    -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" \
    -DCMAKE_EXE_LINKER_FLAGS="-Wl,--as-needed -Wl,--no-undefined -Wl,-z,now"
tasks +1
tools/build-lock.sh cmake --build build-distro
tasks +1
env -u ANTS_OSC133_KEY ctest --test-dir build-distro --output-on-failure -j4 -LE 'perf|e2e'
tasks +1
