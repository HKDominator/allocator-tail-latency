# A pinned environment for building and testing the harness.
#
# What this image is for, and what it is not for.
#
# It is for reproducing the *build* and the *test suite* on a machine that has
# nothing installed: one command, no apt, no toolchain decisions, and the four
# allocators at known versions.
#
# It is not for producing the measurements the report quotes. A container
# shares the host kernel, so the numbers would still be this kernel's numbers,
# and the container adds its own cgroup nesting between the harness and the
# counters it reads. More importantly the measurements have to come from a
# machine whose transparent-hugepage setting, frequency governor and background
# load are known and recorded, and a container changes none of those while
# making them harder to see. Campaign runs happen on the host; this image
# proves the code builds and passes its tests anywhere.
#
# Ubuntu 24.04 to match the development machine, so a failure here is a real
# difference rather than a distribution difference.
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

# Versions are pinned to the release, not to a floating tag, so this image
# builds the same way next year. The allocator versions in particular matter:
# jemalloc's decay behaviour and tcmalloc's release policy have both changed
# between releases in ways that would move these results.
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential=12.10ubuntu1 \
        cmake \
        git \
        ca-certificates \
        python3 \
        libjemalloc2 \
        libjemalloc-dev \
        libtcmalloc-minimal4t64 \
        libgoogle-perftools-dev \
        libmimalloc2.0 \
        libmimalloc-dev \
    && rm -rf /var/lib/apt/lists/*

# Build and run as an unprivileged user. The campaign is designed to need no
# root at run time, and building as root would hide a place where it crept in.
RUN useradd --create-home --shell /bin/bash atl
USER atl
WORKDIR /home/atl/src

COPY --chown=atl:atl . .

# Out-of-tree build, matching scripts/build.sh.
ENV ATL_BUILD_DIR=/home/atl/build
RUN cmake -S . -B "$ATL_BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
    && cmake --build "$ATL_BUILD_DIR" -j "$(nproc)"

ENV PATH="/home/atl/build:${PATH}"
ENV PYTHONPATH="/home/atl/src/orchestrator"

# Default: prove the thing works. ctest covers the harness, unittest covers the
# orchestrator and the cross-language histogram check.
CMD ["sh", "-c", "ctest --test-dir \"$ATL_BUILD_DIR\" --output-on-failure && cd /home/atl/src && python3 -m unittest discover -s orchestrator -t orchestrator"]
