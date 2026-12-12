cmake_minimum_required(VERSION 3.25)
project(n64_native LANGUAGES CXX)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/compute_version.py"
  OUTPUT_VARIABLE N64_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "n64-native ${N64_VERSION}")
file(WRITE "${CMAKE_BINARY_DIR}/toolchain.txt"
  "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\n${CMAKE_VERSION}\n${CMAKE_BUILD_TYPE}\n${N64_VERSION}\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/scripts/compute_version.py" "${PROJECT_SOURCE_DIR}/.git/HEAD")
if(EXISTS "${PROJECT_SOURCE_DIR}/.git/refs/heads/main")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/.git/refs/heads/main")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_options(/W4 /permissive- /utf-8)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(content STATIC src/content/cartridge.cpp src/content/sha256.cpp src/content/catalog.cpp)
target_include_directories(content PUBLIC include)
add_executable(n64-native src/cli/main.cpp)
target_link_libraries(n64-native PRIVATE content)
target_compile_definitions(n64-native PRIVATE N64_VERSION="${N64_VERSION}")
install(TARGETS n64-native RUNTIME DESTINATION .)
install(FILES LICENSE THIRD_PARTY_NOTICES.md deps.lock.json DESTINATION .)

enable_testing()
add_test(NAME content.cli COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/content.py"
  "$<TARGET_FILE:n64-native>" "${N64_VERSION}")
add_test(NAME version.rules COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/version.py")
add_test(NAME distribution.gates COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/distribution.py")
add_test(NAME aot.discovery COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/analysis.py")
set_tests_properties(content.cli version.rules distribution.gates aot.discovery PROPERTIES TIMEOUT 60)
