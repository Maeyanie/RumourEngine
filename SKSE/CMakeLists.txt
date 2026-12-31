cmake_minimum_required(VERSION 3.21)

project(
    RumourEngine
    VERSION 1.6.0
    DESCRIPTION "Group-level rumour mills for SkyrimNet"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(CommonLibSSE CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(ZLIB REQUIRED)

set(SOURCES
    src/Plugin.cpp
    src/SkyrimNet.cpp
    src/Settings.cpp
    src/PluginScan.cpp
    src/Ini.cpp
    src/Mills.cpp
    src/Database.cpp
    src/Session.cpp
    src/Api.cpp
    src/Papyrus.cpp
    src/Rumours.cpp
    src/Delivery.cpp
    src/Gossip.cpp
    src/Never.cpp
    src/OldNews.cpp
    src/Promote.cpp
    src/Quests.cpp
    src/GossipStarter.cpp
    src/Spread.cpp
    src/Retell.cpp
    src/Harvest.cpp
    src/Placements.cpp
    src/Runtime.cpp
    src/Text.cpp
    src/Wording.cpp
    src/Report.cpp
)

# The prompts and wording.ini go into the DLL as they ship (src/Shipped.h).
set(LAYER_PROMPTS "${CMAKE_CURRENT_SOURCE_DIR}/Plugins/SkyrimNet/external/maeyanie.rumourengine/prompts")
set(WORDING_INI "${CMAKE_CURRENT_SOURCE_DIR}/Plugins/RumourEngine/wording.ini")
file(GLOB_RECURSE PROMPT_FILES CONFIGURE_DEPENDS "${LAYER_PROMPTS}/*.prompt")
set(SHIPPED_CPP "${CMAKE_CURRENT_BINARY_DIR}/Shipped.cpp")
add_custom_command(
    OUTPUT "${SHIPPED_CPP}"
    COMMAND ${CMAKE_COMMAND} "-DPROMPTS=${LAYER_PROMPTS}" "-DWORDING=${WORDING_INI}" "-DOUT=${SHIPPED_CPP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedShipped.cmake"
    DEPENDS ${PROMPT_FILES} "${WORDING_INI}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedShipped.cmake"
    COMMENT "Putting the shipped prompts and wording into the DLL"
)
list(APPEND SOURCES "${SHIPPED_CPP}")

# A plain DLL, not CommonLib's add_commonlibsse_plugin: that writes the SKSE
# plugin declaration itself and can't set the Address Library format 5 flag
# Skyrim 1.7 needs. src/Plugin.cpp declares the plugin instead.
add_library(${PROJECT_NAME} SHARED ${SOURCES})
target_link_libraries(${PROJECT_NAME} PRIVATE CommonLibSSE::CommonLibSSE)
target_compile_definitions(
    ${PROJECT_NAME}
    PRIVATE
        RUMOURENGINE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        RUMOURENGINE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        RUMOURENGINE_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)

target_include_directories(
    ${PROJECT_NAME}
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(
    ${PROJECT_NAME}
    PRIVATE
        nlohmann_json::nlohmann_json
        unofficial::sqlite3::sqlite3
        ZLIB::ZLIB
)

target_precompile_headers(
    ${PROJECT_NAME}
    PRIVATE
        src/PCH.h
)

# FactionEngine needed this to dodge an MSVC internal compiler error (C1001)
# in CommonLibSSE's heavy templates; the same compiler builds this.
if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE /d2ReducedOptimizeHugeFunctions /utf-8)
endif()

# Copy the DLL into the MO2 mod folder when SKYRIM_MODS_FOLDER is set.
if(DEFINED ENV{SKYRIM_MODS_FOLDER})
    set(OUTPUT_FOLDER "$ENV{SKYRIM_MODS_FOLDER}/RumourEngine/SKSE/Plugins")
    add_custom_command(
        TARGET ${PROJECT_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${PROJECT_NAME}>
            "${OUTPUT_FOLDER}/$<TARGET_FILE_NAME:${PROJECT_NAME}>"
        COMMENT "Copying ${PROJECT_NAME} to ${OUTPUT_FOLDER}"
    )
endif()
