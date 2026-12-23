cmake_minimum_required(VERSION 3.20)
project(CoreUnpin LANGUAGES CXX)
if(NOT WIN32)
  message(FATAL_ERROR "This builds a Windows DLL (Proton loads it on Linux). On Linux use: cmake -B build -DCMAKE_TOOLCHAIN_FILE=mingw-w64.cmake")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
include(FetchContent)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG 1ddd7ee13d12cf2663ca175141e38398fab39711) # v1.93.1
FetchContent_MakeAvailable(imgui)
set(IMGUI_DIR ${imgui_SOURCE_DIR})
add_compile_definitions(UNICODE _UNICODE _WIN32_WINNT=0x0A00 NOMINMAX)

if(NOT MSVC)
  add_link_options(-static)
endif()

add_library(imgui STATIC ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/backends/imgui_impl_dx12.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_link_libraries(imgui PUBLIC d3d12 dxgi d3dcompiler)

add_executable(fake_game fake_game.cpp)
target_link_libraries(fake_game PRIVATE d3d12 dxgi dinput8 dxguid)

foreach(target core_unpin core_unpin_test)
  add_library(${target} SHARED core_unpin.cpp)
  target_link_libraries(${target} PRIVATE imgui dxguid)
  set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME dinput8
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/$<IF:$<STREQUAL:${target},core_unpin>,dist,test>
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib/${target})
endforeach()
target_compile_definitions(core_unpin_test PRIVATE TESTING)

if(MSVC)
  foreach(target core_unpin core_unpin_test fake_game)
    target_compile_options(${target} PRIVATE /W4 /utf-8)
  endforeach()
  target_compile_definitions(fake_game PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

enable_testing()
foreach(mode normal unknown plain)
  set(dir ${CMAKE_BINARY_DIR}/run_${mode})
  file(MAKE_DIRECTORY ${dir})
  add_custom_command(TARGET fake_game POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:fake_game> ${dir})
  if(NOT mode STREQUAL plain)
    add_custom_command(TARGET core_unpin_test POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:core_unpin_test> ${dir})
  endif()
  add_test(NAME ${mode} COMMAND ${dir}/fake_game${CMAKE_EXECUTABLE_SUFFIX} ${mode} WORKING_DIRECTORY ${dir})
  set_tests_properties(${mode} PROPERTIES TIMEOUT 60)
endforeach()
