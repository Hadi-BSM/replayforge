cmake_minimum_required(VERSION 3.20)
project(replayforge CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(RF_BUILD_TESTS "Build the GoogleTest suite" ON)
option(RF_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

add_compile_options(-Wall -Wextra -Wpedantic)
if(RF_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(replayforge src/sim.cpp src/raft.cpp src/lin.cpp src/harness.cpp)
target_include_directories(replayforge PUBLIC include)
target_link_libraries(replayforge PUBLIC Threads::Threads)

add_executable(rf tools/rf.cpp)
target_link_libraries(rf PRIVATE replayforge)

if(RF_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
  add_executable(rf_tests
    tests/test_rng.cpp tests/test_sim.cpp tests/test_disk_faults.cpp
    tests/test_lin.cpp tests/test_raft.cpp tests/test_minimize.cpp)
  target_link_libraries(rf_tests PRIVATE replayforge GTest::gtest_main)
  include(GoogleTest)
  gtest_discover_tests(rf_tests DISCOVERY_TIMEOUT 60)
endif()
