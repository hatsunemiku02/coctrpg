cmake_minimum_required(VERSION 3.16)

project(coctrpg LANGUAGES C CXX)

option(COCTRPG_ENABLE_FTS5 "Build the SQLite FTS5 rule retrieval backend" ON)
find_package(Threads REQUIRED)

if(COCTRPG_ENABLE_FTS5)
    add_library(coctrpg_sqlite STATIC third_party/sqlite/sqlite3.c)
    target_include_directories(coctrpg_sqlite PUBLIC third_party/sqlite)
    target_compile_definitions(coctrpg_sqlite PRIVATE
        SQLITE_ENABLE_FTS5 SQLITE_OMIT_LOAD_EXTENSION
    )
    target_link_libraries(coctrpg_sqlite PRIVATE Threads::Threads)
    if(UNIX)
        target_link_libraries(coctrpg_sqlite PRIVATE m)
    endif()
    set_target_properties(coctrpg_sqlite PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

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
    src/record/record.cc
    src/ai/agent/agent.cc
    src/ai/agent/agent_host.cc
    src/ai/agent/agent_factory.cc
    src/ai/agent/native/native_agent.cc
    src/ai/agent/native/native_context.cc
    src/ai/agent/native/native_publication.cc
    src/ai/agent/native/native_state.cc
    src/ai/agent/native/native_turn.cc
    src/ai/agent/opencode/transport.cc
    src/ai/agent/opencode/mcp_bridge.cc
    src/ai/agent/opencode/opencode_agent.cc
    src/ai/agent/opencode/opencode_state.cc
    src/ai/model/model_client.cc
    src/ai/model/model_client_factory.cc
    src/ai/model/protocol/chat_completions.cc
    src/ai/model/protocol/chat_completion_stream.cc
    src/ai/agent/native/input_budget.cc
    src/ai/model/ollama/ollama_model_client.cc
    src/ai/model/openai/openai_model_client.cc
    src/ai/model/openai/openai_responses_model_client.cc
    src/ai/scheduler/response_scheduler.cc
    src/chat/chat.cc
    src/game/character_permissions.cc
    src/game/chat_permissions.cc
    src/game/dice_permissions.cc
    src/game/game.cc
    src/game/participant_manager.cc
    src/game/progress_permissions.cc
    src/game/retrieval_approvals.cc
    src/materials/materials.cc
    src/materials/scenario_library.cc
    src/materials/keyword_retriever.cc
    src/robots/tool_robot.cc
    src/robots/function_tools.cc
    src/tools/character_manager.cc
    src/tools/check.cc
    src/tools/combat_tracker.cc
    src/tools/dice_roller.cc
    src/tools/progress.cc
)
if(COCTRPG_ENABLE_FTS5)
    target_sources(coctrpg_runtime PRIVATE src/materials/fts5_retriever.cc)
    target_link_libraries(coctrpg_runtime PRIVATE coctrpg_sqlite)
else()
    target_sources(coctrpg_runtime PRIVATE src/materials/fts5_unavailable.cc)
endif()

target_include_directories(coctrpg_runtime
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(coctrpg_runtime
    PUBLIC nlohmann_json::nlohmann_json
    PRIVATE CURL::libcurl Threads::Threads
)
target_compile_features(coctrpg_runtime PUBLIC cxx_std_17)
if(WIN32)
    target_link_libraries(coctrpg_runtime PRIVATE ws2_32)
endif()

add_executable(coctrpg_cli
    apps/console/config.cc
    apps/console/main.cc
    apps/console/console.cc
)
if(WIN32)
    target_sources(coctrpg_cli PRIVATE apps/console/input_windows.cc)
else()
    target_sources(coctrpg_cli PRIVATE apps/console/input_posix.cc)
    find_path(LIBEDIT_INCLUDE_DIR histedit.h)
    find_library(LIBEDIT_LIBRARY NAMES edit)
    if(NOT LIBEDIT_INCLUDE_DIR OR NOT LIBEDIT_LIBRARY)
        message(FATAL_ERROR "Console input requires libedit (libedit-dev on Linux).")
    endif()
    target_include_directories(coctrpg_cli PRIVATE "${LIBEDIT_INCLUDE_DIR}")
    target_link_libraries(coctrpg_cli PRIVATE "${LIBEDIT_LIBRARY}")
endif()
target_link_libraries(coctrpg_cli
    PRIVATE coctrpg_runtime nlohmann_json::nlohmann_json
)

add_executable(coctrpg_scenario apps/scenario/main.cc)
target_link_libraries(coctrpg_scenario PRIVATE coctrpg_runtime)
set_target_properties(coctrpg_scenario PROPERTIES CXX_EXTENSIONS OFF)

set_target_properties(coctrpg_runtime coctrpg_cli PROPERTIES
    CXX_EXTENSIONS OFF
)

include(CTest)
if(BUILD_TESTING)
    add_executable(coctrpg_agent_runtime_test tests/agent_runtime_test.cc apps/console/config.cc)
    target_include_directories(coctrpg_agent_runtime_test PRIVATE apps/console)
    target_link_libraries(coctrpg_agent_runtime_test PRIVATE coctrpg_runtime)
    add_test(NAME agent_runtime COMMAND coctrpg_agent_runtime_test)
    add_executable(coctrpg_interrupt_test tests/interrupt_test.cc)
    target_include_directories(coctrpg_interrupt_test PRIVATE src)
    target_link_libraries(coctrpg_interrupt_test PRIVATE coctrpg_runtime)
    add_test(NAME sentence_stream COMMAND coctrpg_interrupt_test)
    add_executable(coctrpg_native_state_test tests/native_state_test.cc)
    target_include_directories(coctrpg_native_state_test PRIVATE src)
    target_link_libraries(coctrpg_native_state_test PRIVATE coctrpg_runtime)
    add_test(NAME native_state COMMAND coctrpg_native_state_test)
    add_executable(coctrpg_opencode_agent_test tests/opencode_agent_test.cc)
    target_link_libraries(coctrpg_opencode_agent_test PRIVATE coctrpg_runtime)
    add_executable(coctrpg_cache_prefix_test tests/cache_prefix_test.cc)
    target_link_libraries(coctrpg_cache_prefix_test PRIVATE coctrpg_runtime)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME opencode_http COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/opencode_http.py"
            "$<TARGET_FILE:coctrpg_opencode_agent_test>")
        set_tests_properties(opencode_http PROPERTIES TIMEOUT 90)
        add_test(NAME interrupt_http COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/interrupt_http.py"
            "$<TARGET_FILE:coctrpg_interrupt_test>" "$<TARGET_FILE:coctrpg_cli>")
        set_tests_properties(interrupt_http PROPERTIES TIMEOUT 90)
        add_test(NAME cache_prefix_http COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/cache_prefix_http.py"
            "$<TARGET_FILE:coctrpg_cache_prefix_test>")
        set_tests_properties(cache_prefix_http PROPERTIES TIMEOUT 90)
    endif()
endif()
