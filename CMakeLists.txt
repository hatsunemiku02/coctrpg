cmake_minimum_required(VERSION 3.16)

project(coctrpg LANGUAGES CXX)

add_library(coctrpg_runtime STATIC
    src/core/session.cc
)

target_include_directories(coctrpg_runtime
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(coctrpg_runtime PUBLIC cxx_std_17)

add_executable(coctrpg_cli
    apps/console/main.cc
)
target_link_libraries(coctrpg_cli PRIVATE coctrpg_runtime)

set_target_properties(coctrpg_runtime coctrpg_cli PROPERTIES
    CXX_EXTENSIONS OFF
)
