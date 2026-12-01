cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(env_monitor)

target_sources(app PRIVATE
    src/main.c
    src/dht11.c
    src/monitor_logic.c
    src/fatal.c
)

if(CONFIG_BOARD_NATIVE_SIM)
    # Simulated bench: DHT11 at protocol level, LDR light level on the
    # emulated ADC, LED probe on the emulated GPIO, boot counter.
    target_include_directories(app PRIVATE sim)
    target_sources(app PRIVATE sim/dht11_sim.c sim/bench.c)
    # Host-side code (runs in the native simulator, with the host C library)
    target_sources(native_simulator INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/sim/boot_count_bottom.c)
else()
    # Real hardware: DHT11 on a GPIO pin
    target_include_directories(app PRIVATE src/port/zephyr)
endif()
