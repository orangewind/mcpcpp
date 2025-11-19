#!/bin/bash

# Exit on any error
set -e

# --- Configuration ---
# The script is in scripts/, so we go up one level to get to the project root.
PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" &>/dev/null && pwd)/.."
BUILD_DIR="${PROJECT_ROOT}/build"
THIRD_PARTY_DIR="${BUILD_DIR}/third_party"
LIBEVENT_INSTALL_DIR="${BUILD_DIR}/install"

# Libevent specific
LIBEVENT_DIR="${THIRD_PARTY_DIR}/libevent"
LIBEVENT_REPO="https://github.com/libevent/libevent.git"
LIBEVENT_TAG="release-2.1.12-stable"

# --- Argument Parsing ---
FORCE_REBUILD_DEPS=false
while [[ "$#" -gt 0 ]]; do
    case $1 in
        --rebuild-deps) FORCE_REBUILD_DEPS=true ;;
        *) echo "Unknown parameter passed to setup_deps.sh: $1"; exit 1 ;;
    esac
    shift
done

# --- Main Dependency Setup Logic ---

echo "--- Checking Dependencies ---"

# Create directories if they don't exist
mkdir -p "${THIRD_PARTY_DIR}"
mkdir -p "${LIBEVENT_INSTALL_DIR}"

# --- Libevent ---
if [ "$FORCE_REBUILD_DEPS" = true ]; then
    echo "[DEPS] Forcing rebuild of all dependencies."
    rm -rf "${THIRD_PARTY_DIR}"
    rm -rf "${LIBEVENT_INSTALL_DIR}"
    # Recreate dirs after cleaning
    mkdir -p "${THIRD_PARTY_DIR}"
    mkdir -p "${LIBEVENT_INSTALL_DIR}"
fi

if [ ! -d "${LIBEVENT_INSTALL_DIR}/lib/cmake/libevent" ]; then
    echo "[DEPS] libevent not found. Building from source..."
    if [ ! -d "${LIBEVENT_DIR}" ]; then
        echo "[DEPS] Cloning libevent..."
        git clone --depth 1 --branch "${LIBEVENT_TAG}" "${LIBEVENT_REPO}" "${LIBEVENT_DIR}"
    else
        echo "[DEPS] libevent source already exists. Skipping clone."
    fi

    echo "[DEPS] Configuring and building libevent..."
    cd "${LIBEVENT_DIR}"
    mkdir -p build && cd build
    cmake .. \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="${LIBEVENT_INSTALL_DIR}" \
        -DEVENT__DISABLE_OPENSSL=ON \
        -DEVENT__DISABLE_TESTS=ON \
        -DEVENT__DISABLE_SAMPLES=ON
    make -j$(nproc)
    make install
    cd "${PROJECT_ROOT}" # Go back to project root
    echo "[DEPS] libevent built and installed to ${LIBEVENT_INSTALL_DIR}"
else
    echo "[DEPS] Found pre-built libevent. Skipping build."
fi

echo "--- Dependencies are ready. ---"
