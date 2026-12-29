cmake_minimum_required(VERSION 3.20)
project(camstream-core VERSION 0.1.0 LANGUAGES CXX)

# Biblioteca estatica MIT, sem GUI e sem dependencia de OBS/Qt/FFmpeg.
# Consumida pelo plugin camstream-link (GPL) e pelo CamStream Bridge.
add_library(camstream-core STATIC
	src/discovery.cpp
	src/link-connection.cpp
	src/status.cpp
	src/usb-discovery.cpp
)
add_library(camstream::core ALIAS camstream-core)

target_include_directories(camstream-core PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
	$<INSTALL_INTERFACE:include>
)
target_compile_features(camstream-core PUBLIC cxx_std_17)

if(MSVC)
	target_compile_options(camstream-core PRIVATE /W4)
else()
	target_compile_options(camstream-core PRIVATE -Wall -Wextra)
endif()

if(WIN32)
	target_link_libraries(camstream-core PUBLIC ws2_32)
else()
	find_package(Threads REQUIRED)
	target_link_libraries(camstream-core PUBLIC Threads::Threads)
endif()

option(CAMSTREAM_CORE_BUILD_TESTS "Compilar testes do camstream-core" OFF)
if(CAMSTREAM_CORE_BUILD_TESTS)
	enable_testing()
	add_executable(camstream-core-tests tests/core-tests.cpp)
	target_link_libraries(camstream-core-tests PRIVATE camstream::core)
	add_test(NAME camstream-core-tests COMMAND camstream-core-tests)
endif()
