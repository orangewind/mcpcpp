cmake_minimum_required(VERSION 3.10)
project(mcpcpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ----------------------------------------------------------------------------
# Options
# ----------------------------------------------------------------------------
option(BUILD_EXAMPLES "Build example applications" ON)
option(BUILD_UT "Build unit tests" OFF)

# Set a default build type if none was specified
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  message(STATUS "Setting build type to 'Release' as none was specified.")
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose the type of build." FORCE)
endif()

# ----------------------------------------------------------------------------
# Find Dependencies (libevent)
# ----------------------------------------------------------------------------
# Prefer using CMAKE_PREFIX_PATH set by build.sh
find_package(libevent CONFIG)
if (libevent_FOUND)
    message(STATUS "Found libevent (from CMAKE_PREFIX_PATH): ${libevent_VERSION}")
    set(LIBEVENT_INCLUDE_DIRS ${libevent_INCLUDE_DIRS})
    set(LIBEVENT_LIBRARIES libevent::core)
else()
    # Fallback to system-wide find
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(LIBEVENT libevent)
    endif()
    if(LIBEVENT_FOUND)
        message(STATUS "Found libevent (from pkg-config): ${LIBEVENT_VERSION}")
        set(LIBEVENT_LIBRARIES ${LIBEVENT_LIBRARIES})
    else()
        message(FATAL_ERROR "libevent not found. Please install it, or use the build.sh script to build it automatically.")
    endif()
endif()

# ----------------------------------------------------------------------------
# Project Source & Library
# ----------------------------------------------------------------------------
include_directories(include)

add_library(mcp_src
  src/event_system.cpp
  src/io.cpp
)
target_include_directories(mcp_src PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_include_directories(mcp_src PRIVATE ${LIBEVENT_INCLUDE_DIRS})
target_link_libraries(mcp_src PRIVATE ${LIBEVENT_LIBRARIES})

# Link evthread/pthreads provider if available
find_library(EVENT_PTHREAD_LIB event_pthreads)
if(EVENT_PTHREAD_LIB)
  message(STATUS "Found event pthread lib: ${EVENT_PTHREAD_LIB}")
  target_link_libraries(mcp_src PRIVATE ${EVENT_PTHREAD_LIB})
endif()

# ----------------------------------------------------------------------------
# Examples
# ----------------------------------------------------------------------------
if(BUILD_EXAMPLES)
    message(STATUS "Building examples")
    add_executable(simple_server examples/simple_server.cpp)
    target_link_libraries(simple_server PRIVATE mcp_src pthread)

    add_executable(simple_client examples/simple_client.cpp)
    target_link_libraries(simple_client PRIVATE mcp_src pthread)

    install(TARGETS simple_server simple_client DESTINATION bin)
endif()


# ----------------------------------------------------------------------------
# Unit Tests
# ----------------------------------------------------------------------------
if(BUILD_UT)
    # Placeholder for unit tests
    # enable_testing()
    # find_package(GTest REQUIRED)
    # add_executable(run_tests tests/main.cpp)
    # target_link_libraries(run_tests PRIVATE mcp_src GTest::GTest GTest::Main)
    # include(GoogleTest)
    # gtest_discover_tests(run_tests)
    message(STATUS "Unit test build is enabled. (No tests implemented yet)")
endif()

# ----------------------------------------------------------------------------
# Install rules
# ----------------------------------------------------------------------------
install(TARGETS mcp_src
    EXPORT mcpcpp-targets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
install(EXPORT mcpcpp-targets
    FILE mcpcpp-targets.cmake
    NAMESPACE mcpcpp::
    DESTINATION lib/cmake/mcpcpp
)