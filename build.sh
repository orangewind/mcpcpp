#!/bin/bash

# Exit on any error
set -e

# --- Configuration ---
PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" &>/dev/null && pwd)"
BUILD_DIR="${PROJECT_ROOT}/build"
INSTALL_DIR="${BUILD_DIR}/install"
SCRIPTS_DIR="${PROJECT_ROOT}/scripts"

# --- Default build options ---
BUILD_TYPE="Release"
BUILD_EXAMPLES="ON"
BUILD_UT="OFF"
CLEAN_BUILD=false
DEPS_ARGS=""

# --- Helper Functions ---
print_usage() {
    echo "Usage: $0 [options]"
    echo ""
    echo "This script builds the mcpcpp project."
    echo ""
    echo "Options:"
    echo "  --type <Debug|Release>    Set build type. (Default: Release)"
    echo "  --examples <ON|OFF>       Enable or disable building examples. (Default: ON)"
    echo "  --ut <ON|OFF>             Enable or disable building unit tests. (Default: OFF)"
    echo "  --clean                   Clean the build directory before building."
    echo "  --rebuild-deps            Force rebuild of all third-party dependencies."
    echo "  -h, --help                Show this help message."
    echo ""
    echo "Example: ./build.sh --type Debug --ut ON"
}

# --- Argument Parsing ---
while [[ "$#" -gt 0 ]]; do
    case $1 in
        --type) BUILD_TYPE="$2"; shift ;;
        --examples) BUILD_EXAMPLES="$2"; shift ;;
        --ut) BUILD_UT="$2"; shift ;;
        --clean) CLEAN_BUILD=true ;;
        --rebuild-deps) DEPS_ARGS="--rebuild-deps" ;;
        -h|--help) print_usage; exit 0 ;;
        *) echo "Unknown parameter passed: $1"; print_usage; exit 1 ;;
    esac
    shift
done

# --- Main Build Logic ---

# 1. Clean if requested
if [ "$CLEAN_BUILD" = true ]; then
    echo "--- Cleaning build directory ---"
    rm -rf "${BUILD_DIR}"
fi

# 2. Setup Dependencies
# Call the dedicated script, passing through relevant arguments
echo "--- Setting up dependencies... ---"
"${SCRIPTS_DIR}/setup_deps.sh" ${DEPS_ARGS}


# 3. Configure and Build the main project
echo "--- Configuring project (Type: ${BUILD_TYPE}, Examples: ${BUILD_EXAMPLES}, UT: ${BUILD_UT}) ---"
mkdir -p "${BUILD_DIR}" # Ensure build dir exists
cd "${BUILD_DIR}"
cmake .. \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DBUILD_EXAMPLES="${BUILD_EXAMPLES}" \
    -DBUILD_UT="${BUILD_UT}" \
    -DCMAKE_PREFIX_PATH="${INSTALL_DIR}"

echo "--- Building project ---"
make -j$(nproc)

cd "${PROJECT_ROOT}"
echo "--- Build complete! ---"
echo "Executables are in ${BUILD_DIR}/"
