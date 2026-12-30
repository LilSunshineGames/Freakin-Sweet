cmake_minimum_required(VERSION 3.20)
# Family Guy Video Game! (Xbox) recompilation.
#
# Players don't need this: FamilyGuyRecomp.exe builds the game from their own disc (see setup/prepare.py).
# packaging/package.py uses it to compile the parts that hold nothing of the game, and a developer who has
# generated src/recomp/gen (see README.md) can build the whole game with it.
project(familyguy C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX)

option(FG_RUNTIME_ONLY "Compile only what does not come from the game" OFF)
set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/xboxrecomp" CACHE PATH "The xboxrecomp toolkit, with this project's changes")
set(SDL2_MINGW "" CACHE PATH "SDL2 for mingw-w64: the x86_64-w64-mingw32 folder of SDL's mingw development archive")

add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)
if(NOT MSVC)
    target_compile_options(xbox_kernel PRIVATE -O3)
endif()

if(WIN32)
    set(GAME_MAIN src/main.c)
else()
    set(GAME_MAIN src/main_posix.c)
endif()
add_subdirectory(achievements/sdk)
add_library(glue OBJECT ${GAME_MAIN} src/recomp_manual.c src/fg_hooks.c src/fg_pad.c src/fg_controls.c src/fg_menu.c src/fg_ach.c src/fg_prompts.c)
target_link_libraries(glue PRIVATE xboxrecomp rl_achievements)
target_include_directories(glue PRIVATE src ${XBOXRECOMP_DIR}/include ${XBOXRECOMP_DIR}/src)
if(WIN32)
    target_include_directories(glue PRIVATE ${SDL2_MINGW}/include/SDL2)
endif()

if(FG_RUNTIME_ONLY)
    # The one header the glue shares with the generated code is the toolkit's own.
    file(COPY ${XBOXRECOMP_DIR}/templates/runtime/recomp_types.h DESTINATION ${CMAKE_BINARY_DIR}/shared/recomp/gen)
    target_include_directories(glue PRIVATE ${CMAKE_BINARY_DIR}/shared)
    add_custom_target(runtime DEPENDS glue rl_achievements xbox_kernel xbox_d3d8 xbox_dsound xbox_input xbox_usb xbox_apu xbox_nv2a xbox_video)
    return()
endif()

file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "src/recomp/gen/*.c")
add_executable(${PROJECT_NAME} WIN32 $<TARGET_OBJECTS:glue> ${RECOMP_GEN_SOURCES})
target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp rl_achievements)
target_include_directories(${PROJECT_NAME} PRIVATE src src/recomp ${XBOXRECOMP_DIR}/include ${XBOXRECOMP_DIR}/src)
if(WIN32)
    enable_language(RC)
    target_sources(${PROJECT_NAME} PRIVATE launcher/icon.rc)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        d3d11 d3dcompiler dxgi dxguid xinput1_4 winmm dbghelp ${SDL2_MINGW}/lib/libSDL2.a
        gdi32 user32 imm32 ole32 oleaut32 version uuid advapi32 setupapi shell32 winmm)
endif()
