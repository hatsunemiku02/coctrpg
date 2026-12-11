cmake_minimum_required(VERSION 3.16)

project(coctrpg LANGUAGES CXX)

find_package(CURL REQUIRED)
find_package(nlohmann_json 3.11 QUIET)
if(NOT nlohmann_json_FOUND)
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    FetchContent_Declare(nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
        URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

add_library(coctrpg_runtime STATIC
    src/ai/agent.cc
    src/ai/model_client.cc
    src/chat/chat.cc
    src/game/character_permissions.cc
    src/game/chat_permissions.cc
    src/game/dice_permissions.cc
    src/game/game.cc
    src/game/participant_manager.cc
    src/game/progress_permissions.cc
    src/materials/materials.cc
    src/robots/tool_robot.cc
    src/robots/function_tools.cc
    src/tools/character_manager.cc
    src/tools/combat_tracker.cc
    src/tools/dice_roller.cc
    src/tools/progress.cc
)

target_include_directories(coctrpg_runtime
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(coctrpg_runtime
    PRIVATE CURL::libcurl nlohmann_json::nlohmann_json
)
target_compile_features(coctrpg_runtime PUBLIC cxx_std_17)

add_executable(coctrpg_cli
    apps/console/config.cc
    apps/console/main.cc
    apps/console/console.cc
)
target_link_libraries(coctrpg_cli
    PRIVATE coctrpg_runtime nlohmann_json::nlohmann_json
)

set_target_properties(coctrpg_runtime coctrpg_cli PROPERTIES
    CXX_EXTENSIONS OFF
)
