cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_dht11)

set(APP_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)

# port/ first: it holds the test version of dht11_port.h
target_include_directories(app PRIVATE port ${APP_DIR}/src ${APP_DIR}/sim)
target_sources(app PRIVATE
    src/test_dht11.c
    ${APP_DIR}/src/dht11.c
    ${APP_DIR}/sim/dht11_sim.c
)
