cmake_minimum_required(VERSION 3.23)
project(open_cx7000 VERSION 0.1.0 LANGUAGES CXX)

find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)
find_package(tinyxml2 CONFIG REQUIRED)
find_path(RAPIDJSON_INCLUDE_DIR rapidjson/writer.h REQUIRED)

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

add_library(cx7000_core STATIC src/discovery.cpp src/ads.cpp src/esi.cpp src/gateway.cpp src/modbus.cpp src/sketch_export.cpp)
target_include_directories(cx7000_core PUBLIC include PRIVATE "${RAPIDJSON_INCLUDE_DIR}")
target_compile_features(cx7000_core PUBLIC cxx_std_20)
target_compile_options(cx7000_core PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(cx7000_core PRIVATE AdsLib tinyxml2::tinyxml2)

add_executable(open-cx7000 src/main.cpp src/web.cpp)
target_link_libraries(open-cx7000 PRIVATE cx7000_core Boost::headers Threads::Threads)
target_compile_options(open-cx7000 PRIVATE -Wall -Wextra -Wpedantic)
install(TARGETS open-cx7000)

include(CTest)
if(BUILD_TESTING)
    add_executable(cx7000_tests tests/gateway.cpp)
    target_link_libraries(cx7000_tests PRIVATE cx7000_core)
    add_test(NAME gateway COMMAND cx7000_tests)
endif()

find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_executable(cx7000-bootpack src/bootpack.cpp)
target_compile_features(cx7000-bootpack PRIVATE cxx_std_20)
target_compile_options(cx7000-bootpack PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(cx7000-bootpack PRIVATE OpenSSL::Crypto)
install(TARGETS cx7000-bootpack)
install(FILES include/cx7000/sketch.hpp DESTINATION include/cx7000)
