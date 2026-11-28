cmake_minimum_required(VERSION 3.16)
project(rhi_v1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rhi_core STATIC
    rhi/core/format_info.cpp
    rhi/core/caps_validator.cpp
)
target_include_directories(rhi_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(rhi_backends STATIC
    rhi/backends/device_factory.cpp
    rhi/backends/null/null_device.cpp
    rhi/backends/null/null_queue.cpp
    rhi/backends/null/null_command_list.cpp
    rhi/backends/null/null_transfer.cpp
    rhi/backends/null/null_pipeline.cpp
    rhi/backends/null/null_bindless_transient.cpp
    rhi/backends/null/null_raytracing.cpp
    rhi/backends/null/null_swapchain.cpp
    rhi/backends/vulkan/vk_loader.cpp
    rhi/backends/vulkan/vk_convert.cpp
    rhi/backends/vulkan/vk_device.cpp
    rhi/backends/vulkan/vk_pipeline.cpp
    rhi/backends/vulkan/vk_queue_cmd.cpp
    rhi/backends/vulkan/vk_swapchain.cpp
)
target_include_directories(rhi_backends PRIVATE third_party)
target_link_libraries(rhi_backends PUBLIC rhi_core)
find_package(Threads REQUIRED)
target_link_libraries(rhi_backends PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

add_library(rhi_platform STATIC
    rhi/platform/vulkan_wsi.cpp
    rhi/platform/window_host.cpp
)
target_include_directories(rhi_platform PRIVATE third_party)
target_link_libraries(rhi_platform PUBLIC rhi_core ${CMAKE_DL_LIBS})

# 自动探测桌面 GLFW 或 SDL2 窗口库（均未安装时自动回退 Headless）
find_package(glfw3 QUIET)
if(glfw3_FOUND)
    target_compile_definitions(rhi_platform PRIVATE RHI_USE_GLFW=1)
    target_link_libraries(rhi_platform PUBLIC glfw)
else()
    find_package(SDL2 QUIET)
    if(SDL2_FOUND)
        target_compile_definitions(rhi_platform PRIVATE RHI_USE_SDL2=1)
        target_link_libraries(rhi_platform PUBLIC SDL2::SDL2)
    endif()
endif()

add_library(minimal_renderer STATIC
    renderer/minimal_renderer.cpp
)
target_link_libraries(minimal_renderer PUBLIC rhi_core)

add_executable(window_app examples/window_app/main.cpp)
target_link_libraries(window_app PRIVATE rhi_backends rhi_platform minimal_renderer)

enable_testing()
foreach(test_name
    test_m1_core_device
    test_m2_m3_barriers_transfer
    test_m4_m7_pipeline_query_lost
    test_m8_m9_bindless_transient_rt)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE rhi_backends minimal_renderer)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

add_executable(test_vulkan_backend tests/test_vulkan_backend.cpp)
target_link_libraries(test_vulkan_backend PRIVATE rhi_backends rhi_platform minimal_renderer)
add_test(NAME test_vulkan_backend COMMAND test_vulkan_backend)
