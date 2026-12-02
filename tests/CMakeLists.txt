# SPDX-License-Identifier: GPL-3.0-or-later

include(GoogleTest)

file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/protocol/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/service/*.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/support/*.cpp"
)

add_executable(aur_tests ${TEST_SOURCES})

target_include_directories(aur_tests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/support"
)

target_link_libraries(aur_tests PRIVATE
  aur_service
  aur_core
  GTest::gtest_main
  GTest::gmock
  pthread
)

gtest_discover_tests(aur_tests DISCOVERY_TIMEOUT 60)
