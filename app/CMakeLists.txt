set(SAVETINKER_UPDATE_REPO "mrissaoussama/SaveTinker" CACHE STRING
    "GitHub owner/repo that publishes SaveTinker releases (empty turns the updater off)")
set(SAVETINKER_DEFAULT_REPO "https://raw.githubusercontent.com/mrissaoussama/savetinker-editors/main/repo/repo.json" CACHE STRING
    "Editor repository added on first start (empty adds none)")
set(SAVETINKER_AUTHOR "mrissaoussama" CACHE STRING "Author shown in the console's homebrew menu")
option(SAVETINKER_AUTOPILOT "Replay <data>/autopilot.txt and save screenshots (for testing)" OFF)

file(GLOB LANG_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/lang/*.json)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/lang_data.hpp
    COMMAND ${CMAKE_COMMAND} -DLANG_DIR=${CMAKE_CURRENT_SOURCE_DIR}/lang -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/lang_data.hpp
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_lang.cmake
    DEPENDS ${LANG_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/embed_lang.cmake
)

set(APP_SOURCES
    app.cpp
    i18n.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/lang_data.hpp
    save_flow.cpp
    screens_editor.cpp
    screens_files.cpp
    ftp_service.cpp
    screens_ftp.cpp
    screens_game.cpp
    screens_creator.cpp
    screens_hex.cpp
    screens_main.cpp
    screens_qr.cpp
    screens_repos.cpp
    textures.cpp
    ui.cpp
)
set(SDL_SOURCES
    main.cpp
    gpu_gl.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_sdl2.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_opengl3.cpp
)
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_sdl2.cpp
    ${PROJECT_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_opengl3.cpp
    PROPERTIES COMPILE_OPTIONS -w)

if(NINTENDO_3DS)
    ctr_add_shader_library(imgui_shader shaders/imgui.v.pica)
    dkp_add_embedded_binary_library(imgui_shader_binary imgui_shader)
    dkp_add_embedded_binary_library(cacert_binary ${PROJECT_SOURCE_DIR}/third_party/cacert/cacert.pem)
    add_executable(SaveTinker ${APP_SOURCES} main_3ds.cpp system_3ds.cpp imgui_impl_citro3d.cpp qr_scanner_3ds.cpp)
    target_link_libraries(SaveTinker PRIVATE imgui_shader_binary cacert_binary citro3d ctru)
else()
    find_package(PkgConfig REQUIRED)
    if(NINTENDO_SWITCH2)
        # The Switch SDL2 package names libnx and Mesa in its pkg-config file; on Switch 2 the same library
        # links against libounce and OunceVK's EGL instead.
        find_library(SDL2_LIBRARY SDL2 REQUIRED)
        find_path(SDL2_INCLUDE SDL.h PATH_SUFFIXES SDL2 REQUIRED)
        pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
        add_library(sdl2_switch2 INTERFACE)
        target_include_directories(sdl2_switch2 INTERFACE ${SDL2_INCLUDE})
        target_link_libraries(sdl2_switch2 INTERFACE ${SDL2_LIBRARY} PkgConfig::EGL)
        add_library(PkgConfig::SDL2 ALIAS sdl2_switch2)
    else()
        pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    endif()

    if(NINTENDO_SWITCH)
        pkg_check_modules(GLES REQUIRED IMPORTED_TARGET glesv2)
        add_executable(SaveTinker ${APP_SOURCES} ${SDL_SOURCES} system_switch.cpp)
        target_compile_definitions(SaveTinker PRIVATE IMGUI_IMPL_OPENGL_ES3)
        target_link_libraries(SaveTinker PRIVATE PkgConfig::SDL2 PkgConfig::GLES)
    else()
        add_executable(SaveTinker ${APP_SOURCES} ${SDL_SOURCES} system_pc.cpp native_dialog.cpp)
        target_compile_definitions(SaveTinker PRIVATE SAVETINKER_EXAMPLES_DIR="${PROJECT_SOURCE_DIR}/examples")
        target_link_libraries(SaveTinker PRIVATE PkgConfig::SDL2)
        if(WIN32)
            target_link_libraries(SaveTinker PRIVATE opengl32 ole32 shell32 uuid)
        else()
            find_package(OpenGL REQUIRED)
            target_link_libraries(SaveTinker PRIVATE OpenGL::GL)
        endif()
    endif()
endif()

target_link_libraries(SaveTinker PRIVATE savetinker_platform savetinker_net imgui stb)
if(NINTENDO_3DS)
    target_link_libraries(SaveTinker PRIVATE quirc)
endif()
target_include_directories(SaveTinker PRIVATE . ${CMAKE_CURRENT_BINARY_DIR})
target_compile_options(SaveTinker PRIVATE -Wall -Wextra)
if(NINTENDO_SWITCH2)
    target_compile_definitions(SaveTinker PRIVATE SAVETINKER_SWITCH2=1)
endif()
if(SAVETINKER_AUTOPILOT)
    target_sources(SaveTinker PRIVATE autopilot.cpp)
    target_compile_definitions(SaveTinker PRIVATE SAVETINKER_AUTOPILOT)
endif()
if(SAVETINKER_UPDATE_REPO)
    target_compile_definitions(SaveTinker PRIVATE SAVETINKER_UPDATE_REPO="${SAVETINKER_UPDATE_REPO}")
endif()
if(SAVETINKER_DEFAULT_REPO)
    target_compile_definitions(SaveTinker PRIVATE SAVETINKER_DEFAULT_REPO="${SAVETINKER_DEFAULT_REPO}")
endif()

if(NINTENDO_3DS)
    set(CTR_RES ${CMAKE_CURRENT_SOURCE_DIR}/res/3ds)
    ctr_generate_smdh(SaveTinker.smdh
        NAME "SaveTinker"
        DESCRIPTION "Save editor"
        AUTHOR "${SAVETINKER_AUTHOR}"
        ICON ${CTR_RES}/icon.png
    )
    ctr_create_3dsx(SaveTinker SMDH SaveTinker.smdh)

    # SaveTinker.cia, when makerom and bannertool are on the PATH (or given with -DMAKEROM=, -DBANNERTOOL=).
    find_program(MAKEROM makerom)
    find_program(BANNERTOOL bannertool)
    if(MAKEROM AND BANNERTOOL)
        set(CIA_DIR ${CMAKE_CURRENT_BINARY_DIR}/cia)
        add_custom_command(
            OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/SaveTinker.cia
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CIA_DIR}
            COMMAND ${BANNERTOOL} makebanner -i ${CTR_RES}/banner.png -a ${CTR_RES}/banner.wav -o ${CIA_DIR}/banner.bnr
            COMMAND ${BANNERTOOL} makesmdh -s SaveTinker -l "Save editor" -p "${SAVETINKER_AUTHOR}"
                    -i ${CTR_RES}/icon.png -o ${CIA_DIR}/icon.icn
            COMMAND ${MAKEROM} -f cia -o ${CMAKE_CURRENT_BINARY_DIR}/SaveTinker.cia -target t -exefslogo
                    -elf $<TARGET_FILE:SaveTinker> -rsf ${CTR_RES}/SaveTinker.rsf
                    -icon ${CIA_DIR}/icon.icn -banner ${CIA_DIR}/banner.bnr
                    -major ${PROJECT_VERSION_MAJOR} -minor ${PROJECT_VERSION_MINOR} -micro ${PROJECT_VERSION_PATCH}
                    -DAPP_TITLE=SaveTinker -DAPP_PRODUCT_CODE=CTR-H-STNK -DAPP_UNIQUE_ID=0xF5A7E
            DEPENDS SaveTinker ${CTR_RES}/SaveTinker.rsf ${CTR_RES}/icon.png ${CTR_RES}/banner.png ${CTR_RES}/banner.wav
            VERBATIM)
        add_custom_target(SaveTinker_cia ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/SaveTinker.cia)
    endif()
elseif(NINTENDO_SWITCH)
    nx_generate_nacp(SaveTinker.nacp
        NAME "SaveTinker"
        AUTHOR "${SAVETINKER_AUTHOR}"
        VERSION "${PROJECT_VERSION}"
    )
    nx_create_nro(SaveTinker NACP SaveTinker.nacp)
endif()
