cmake_minimum_required(VERSION 3.5)
project(mcp_test LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig QUIET)
set(LIBEVENT_FOUND OFF)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBEVENT libevent)
  if(LIBEVENT_FOUND)
    message(STATUS "Found libevent via pkg-config: ${LIBEVENT_VERSION}")
  endif()
endif()

# Fallback: try to locate event2 header and libevent libraries without pkg-config
if(NOT LIBEVENT_FOUND)
  find_path(EVENT_INCLUDE_DIR event2/event.h)
  # common lib names: event, event_core, event_extra
  find_library(EVENT_LIB event)
  if(NOT EVENT_LIB)
    find_library(EVENT_LIB event_core)
  endif()
  if(EVENT_INCLUDE_DIR AND EVENT_LIB)
    set(LIBEVENT_FOUND ON)
    set(LIBEVENT_INCLUDE_DIRS ${EVENT_INCLUDE_DIR})
    set(LIBEVENT_LIBRARIES ${EVENT_LIB})
    message(STATUS "Found libevent via fallback: include=${EVENT_INCLUDE_DIR} lib=${EVENT_LIB}")
  else()
    message(STATUS "libevent not found by pkg-config or fallback search; install libevent dev package to build")
  endif()
endif()

include_directories(${CMAKE_SOURCE_DIR}/include)
if(LIBEVENT_FOUND)
  include_directories(${LIBEVENT_INCLUDE_DIRS})
  link_directories(${LIBEVENT_LIBRARY_DIRS})
endif()

add_library(mcp_src
  src/event_system.cpp
  src/io.cpp
)

target_include_directories(mcp_src PRIVATE ${CMAKE_SOURCE_DIR}/include ${LIBEVENT_INCLUDE_DIRS})
target_compile_options(mcp_src PRIVATE -O2)

if(LIBEVENT_FOUND)
  target_link_libraries(mcp_src PRIVATE ${LIBEVENT_LIBRARIES})
endif()

# Link evthread/pthreads provider if available (some distros provide separate lib)
find_library(EVENT_PTHREAD_LIB event_pthreads)
if(EVENT_PTHREAD_LIB)
  message(STATUS "Found event pthread lib: ${EVENT_PTHREAD_LIB}")
  target_link_libraries(mcp_src PRIVATE ${EVENT_PTHREAD_LIB})
endif()

add_executable(simple_server examples/simple_server.cpp)
target_link_libraries(simple_server PRIVATE mcp_src ${LIBEVENT_LIBRARIES} pthread)

add_executable(simple_client examples/simple_client.cpp)
target_link_libraries(simple_client PRIVATE mcp_src ${LIBEVENT_LIBRARIES} pthread)

install(TARGETS simple_server simple_client DESTINATION bin)
