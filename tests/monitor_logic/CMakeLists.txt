cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_monitor_logic)

set(APP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_include_directories(app PRIVATE ${APP_DIR}/src)
target_sources(app PRIVATE
    src/test_monitor_logic.c
    ${APP_DIR}/src/monitor_logic.c
)
