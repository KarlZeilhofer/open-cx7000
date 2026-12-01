cmake_minimum_required(VERSION 3.23)
project(open_cx7000 VERSION 0.1.0 LANGUAGES CXX)
include(GNUInstallDirs)

find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)
find_package(tinyxml2 CONFIG REQUIRED)
find_path(RAPIDJSON_INCLUDE_DIR rapidjson/writer.h REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)

set(CX7000_ADS_SOURCE "" CACHE PATH "Use a local Beckhoff ADS source checkout")
if(NOT CX7000_ADS_SOURCE)
    include(FetchContent)
    FetchContent_Declare(beckhoff_ads
        GIT_REPOSITORY https://github.com/Beckhoff/ADS.git
        GIT_TAG 24e598a113edfdc0d34414bfefb847930d94cb87
        SOURCE_SUBDIR AdsLib)
    FetchContent_MakeAvailable(beckhoff_ads)
else()
    add_subdirectory("${CX7000_ADS_SOURCE}/AdsLib" "${CMAKE_CURRENT_BINARY_DIR}/ads")
endif()
target_compile_definitions(AdsLib PRIVATE CONFIG_DEFAULT_LOGLEVEL=2)
target_compile_features(AdsLib PRIVATE cxx_std_17)

add_library(cx7000_boot_image STATIC src/boot_image.cpp src/sketch_module.cpp)
target_include_directories(cx7000_boot_image PUBLIC include)
target_compile_features(cx7000_boot_image PUBLIC cxx_std_20)
target_compile_options(cx7000_boot_image PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(cx7000_boot_image PRIVATE OpenSSL::Crypto)

add_library(cx7000_core STATIC src/discovery.cpp src/ads.cpp src/boot_deploy.cpp src/boot_map.cpp src/boot_seed_config.cpp src/boot_seed_plc_config.cpp src/bootstrap_config.cpp src/bootstrap_sd.cpp src/native_profile.cpp src/native_topology.cpp src/native_startup_templates.cpp src/native_retain_config.cpp src/esi.cpp src/gateway.cpp src/io_program.cpp src/modbus.cpp src/sketch_export.cpp src/project.cpp)
target_include_directories(cx7000_core PUBLIC include PRIVATE "${RAPIDJSON_INCLUDE_DIR}")
target_compile_features(cx7000_core PUBLIC cxx_std_20)
target_compile_options(cx7000_core PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(cx7000_core PRIVATE
    CX7000_SOURCE_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}"
    CX7000_INSTALLED_RESOURCES="${CMAKE_INSTALL_FULL_DATADIR}/open-cx7000")
target_link_libraries(cx7000_core PRIVATE AdsLib tinyxml2::tinyxml2 cx7000_boot_image)

add_executable(open-cx7000 src/main.cpp src/web.cpp src/panel.cpp)
target_link_libraries(open-cx7000 PRIVATE cx7000_core Boost::headers Threads::Threads)
target_include_directories(open-cx7000 PRIVATE "${RAPIDJSON_INCLUDE_DIR}")
target_compile_options(open-cx7000 PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS open-cx7000)

include(CTest)
if(BUILD_TESTING)
    add_executable(cx7000_esi_test tests/esi.cpp)
    target_link_libraries(cx7000_esi_test PRIVATE cx7000_core)
    add_test(NAME esi_scalar_consistency COMMAND cx7000_esi_test)

    add_executable(cx7000_project_test tests/project.cpp)
    target_link_libraries(cx7000_project_test PRIVATE cx7000_core)
    add_test(NAME project_import COMMAND cx7000_project_test)

    add_executable(cx7000_bootstrap_config_test tests/bootstrap_config.cpp)
    target_link_libraries(cx7000_bootstrap_config_test PRIVATE cx7000_core)
    add_test(NAME bootstrap_config COMMAND cx7000_bootstrap_config_test)

    add_executable(cx7000_bootstrap_sd_test tests/bootstrap_sd.cpp)
    target_link_libraries(cx7000_bootstrap_sd_test PRIVATE cx7000_core)
    add_test(NAME bootstrap_sd COMMAND cx7000_bootstrap_sd_test)

    add_executable(cx7000_boot_seed_config_test tests/boot_seed_config.cpp)
    target_link_libraries(cx7000_boot_seed_config_test PRIVATE cx7000_core tinyxml2::tinyxml2)
    add_test(NAME boot_seed_config COMMAND cx7000_boot_seed_config_test)

    add_executable(cx7000_native_retain_config_test tests/native_retain_config.cpp)
    target_link_libraries(cx7000_native_retain_config_test PRIVATE cx7000_core)
    add_test(NAME native_retain_config COMMAND cx7000_native_retain_config_test)

    add_executable(cx7000_native_spi_test tests/native_spi.cpp examples/standalone/native_spi.cpp)
    target_include_directories(cx7000_native_spi_test PRIVATE include)
    target_compile_features(cx7000_native_spi_test PRIVATE cxx_std_20)
    add_test(NAME native_spi COMMAND cx7000_native_spi_test)

    add_executable(cx7000_native_retain_test tests/native_retain.cpp examples/standalone/native_retain.cpp examples/standalone/native_services.cpp)
    target_include_directories(cx7000_native_retain_test PRIVATE include)
    target_compile_features(cx7000_native_retain_test PRIVATE cxx_std_20)
    add_test(NAME native_retain COMMAND cx7000_native_retain_test)

    add_executable(cx7000_tests tests/gateway.cpp)
    target_link_libraries(cx7000_tests PRIVATE cx7000_core)
    add_test(NAME gateway COMMAND cx7000_tests)

    add_executable(cx7000_boot_map_test tests/boot_map.cpp)
    target_link_libraries(cx7000_boot_map_test PRIVATE cx7000_core)
    add_test(NAME receiver_boot_map COMMAND cx7000_boot_map_test)

    add_executable(cx7000_io_compiler_test tests/io_compiler.cpp)
    target_link_libraries(cx7000_io_compiler_test PRIVATE cx7000_core)
    add_test(NAME io_configuration_compiler COMMAND cx7000_io_compiler_test)

    add_executable(cx7000_io_program_test tests/io_program.cpp)
    target_link_libraries(cx7000_io_program_test PRIVATE cx7000_core)
    add_test(NAME io_program_guards COMMAND cx7000_io_program_test)

    add_executable(cx7000_boot_image_test tests/boot_image.cpp)
    target_link_libraries(cx7000_boot_image_test PRIVATE cx7000_boot_image)
    add_test(NAME boot_image COMMAND cx7000_boot_image_test)

    add_executable(cx7000_sketch_module_test tests/sketch_module.cpp)
    target_link_libraries(cx7000_sketch_module_test PRIVATE cx7000_boot_image)
    add_test(NAME sketch_module COMMAND cx7000_sketch_module_test)

    add_executable(cx7000_native_profile_test tests/native_profile.cpp)
    target_link_libraries(cx7000_native_profile_test PRIVATE cx7000_core)
    add_test(NAME native_profiles COMMAND cx7000_native_profile_test)

    add_executable(cx7000_native_startup_templates_test tests/native_startup_templates.cpp)
    target_link_libraries(cx7000_native_startup_templates_test PRIVATE cx7000_core)
    add_test(NAME native_startup_templates COMMAND cx7000_native_startup_templates_test)

    add_executable(cx7000_native_topology_test tests/native_topology.cpp)
    target_link_libraries(cx7000_native_topology_test PRIVATE cx7000_core)
    add_test(NAME native_topology COMMAND cx7000_native_topology_test)

    add_executable(cx7000_native_services_test tests/native_services.cpp examples/standalone/native_services.cpp)
    target_include_directories(cx7000_native_services_test PRIVATE include)
    target_compile_features(cx7000_native_services_test PRIVATE cxx_std_20)
    add_test(NAME native_services COMMAND cx7000_native_services_test)

    add_executable(cx7000_retain_transport_test tests/retain_transport.cpp)
    target_link_libraries(cx7000_retain_transport_test PRIVATE cx7000_core Threads::Threads)
    add_test(NAME retain_transport COMMAND cx7000_retain_transport_test)
    set_tests_properties(retain_transport PROPERTIES TIMEOUT 30)

    add_executable(cx7000_process_transport_test tests/process_transport.cpp)
    target_link_libraries(cx7000_process_transport_test PRIVATE cx7000_core Threads::Threads)
    add_test(NAME process_transport COMMAND cx7000_process_transport_test)
    set_tests_properties(process_transport PROPERTIES TIMEOUT 30)

    add_executable(cx7000_arduino_values_test tests/arduino_values.cpp)
    target_include_directories(cx7000_arduino_values_test PRIVATE include)
    target_compile_features(cx7000_arduino_values_test PRIVATE cxx_std_20)
    add_test(NAME arduino_values COMMAND cx7000_arduino_values_test)

    add_executable(cx7000_boot_deploy_test tests/boot_deploy.cpp)
    target_link_libraries(cx7000_boot_deploy_test PRIVATE cx7000_core)
    add_test(NAME boot_deployment COMMAND cx7000_boot_deploy_test)

    add_executable(cx7000_boot_transport_test tests/boot_transport.cpp)
    target_link_libraries(cx7000_boot_transport_test PRIVATE cx7000_core Threads::Threads)
    add_test(NAME boot_ads_transport COMMAND cx7000_boot_transport_test)
    set_tests_properties(boot_ads_transport PROPERTIES TIMEOUT 20)

    add_executable(cx7000_pdo_server_test tests/pdo_server.cpp src/web.cpp src/panel.cpp)
    target_link_libraries(cx7000_pdo_server_test PRIVATE cx7000_core Boost::headers Threads::Threads)
    target_include_directories(cx7000_pdo_server_test PRIVATE "${RAPIDJSON_INCLUDE_DIR}")
    target_compile_options(cx7000_pdo_server_test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME pdo_web_configuration COMMAND cx7000_pdo_server_test)
    set_tests_properties(pdo_web_configuration PROPERTIES TIMEOUT 20)

    add_executable(cx7000_server_test tests/server.cpp)
    target_compile_features(cx7000_server_test PRIVATE cxx_std_20)
    target_link_libraries(cx7000_server_test PRIVATE Boost::headers Threads::Threads)
    add_test(NAME modbus_port_change COMMAND cx7000_server_test $<TARGET_FILE:open-cx7000>)
    set_tests_properties(modbus_port_change PROPERTIES TIMEOUT 15)
endif()

add_executable(cx7000-bootpack src/bootpack.cpp)
target_compile_features(cx7000-bootpack PRIVATE cxx_std_20)
target_compile_options(cx7000-bootpack PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(cx7000-bootpack PRIVATE cx7000_boot_image)
install(TARGETS cx7000-bootpack)
install(FILES include/cx7000/sketch.hpp DESTINATION include/cx7000)
install(FILES include/cx7000/arduino.hpp include/cx7000/sketch_runtime.hpp DESTINATION include/cx7000)
install(FILES include/cx7000/process_image.hpp include/cx7000/process_wire.hpp include/cx7000/diagnostics.hpp
    include/cx7000/native_services.hpp include/cx7000/retain.hpp include/cx7000/native_retain.hpp include/cx7000/native_spi.hpp DESTINATION include/cx7000)
install(FILES include/Arduino.h DESTINATION include)
install(FILES include/Arduino.h DESTINATION "${CMAKE_INSTALL_DATADIR}/open-cx7000/include")
install(FILES include/cx7000/output_frame.hpp include/cx7000/watchdog.hpp include/cx7000/sketch.hpp
    include/cx7000/arduino.hpp include/cx7000/sketch_runtime.hpp
    include/cx7000/process_image.hpp include/cx7000/process_wire.hpp include/cx7000/diagnostics.hpp include/cx7000/native_services.hpp include/cx7000/retain.hpp include/cx7000/native_retain.hpp include/cx7000/native_spi.hpp
    DESTINATION "${CMAKE_INSTALL_DATADIR}/open-cx7000/include/cx7000")
install(FILES examples/standalone/entry.cpp examples/standalone/output_receiver.cpp
    examples/standalone/output_receiver_memory.hpp examples/standalone/watchdog-reference.ld
    examples/standalone/sketch_runtime.cpp examples/standalone/sketch_module.ld examples/standalone/sketch_trampoline.S
    examples/standalone/seed_plc.S examples/standalone/seed_plc.ld examples/standalone/seed_plc_task.cpp
    examples/standalone/native_services.cpp examples/standalone/native_retain.cpp examples/standalone/native_spi.cpp
    DESTINATION "${CMAKE_INSTALL_DATADIR}/open-cx7000/examples/standalone")
