add_executable (d2x-redux
    ai.c
    ai2.c
    aipath.c
    automap.c
    bm.c
    cntrlcen.c
    collide.c
    cockpit3d.c
    vr.c
    config.c
    console.c
    controls.c
    credits.c
    digiobj.c
    dumpmine.c
    effects.c
    endlevel.c
    escort.c
    fireball.c
    fuelcen.c
    fvi.c
    game.c
    gamecntl.c
    gamefont.c
    gamemine.c
    gamepal.c
    gamerend.c
    customsnd.c
    gamesave.c
    gameseg.c
    gameseq.c
    gauges.c
    hostage.c
    hud.c
    inferno.c
    kconfig.c
    kmatrix.c
    laser.c
    lighting.c
    menu.c
    mglobal.c
    mission.c
    morph.c
    movie.c
    multi.c
    multibot.c
    newdemo.c
    newmenu.c
    object.c
    paging.c
    physics.c
    piggy.c
    player.c
    playsave.c
    polyobj.c
    powerup.c
    render.c
    shieldfx.c
    robot.c
    scores.c
    segment.c
    slew.c
    songs.c
    state.c
    switch.c
    terrain.c
    texmerge.c
    text.c
    titles.c
    vclip.c
    wall.c
    weapon.c
    )

include_directories(${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/arch/include)

target_compile_definitions(d2x-redux PUBLIC
    DXX_VERSION_MAJORi=${PROJECT_VERSION_MAJOR}
    DXX_VERSION_MINORi=${PROJECT_VERSION_MINOR}
    DXX_VERSION_MICROi=$<IF:$<BOOL:${PROJECT_VERSION_MICRO}>,${PROJECT_VERSION_MICRO},0>
    )

include(CheckTypeSize)
check_type_size("ssize_t" SIZEOF_SSIZE_T LANGUAGE C)
if(NOT "${SIZEOF_SSIZE_T}" STREQUAL "")
    target_compile_definitions(d2x-redux PUBLIC HAVE_SSIZE_T=1)
endif()

if(OPENGL)
    target_link_libraries(d2x-redux PRIVATE arch_ogl xmodel)
endif()

if(SDLMIXER)
    target_link_libraries(d2x-redux PUBLIC ${SDL_MIXER_LIBRARIES})
endif()

if(EDITOR)
    target_sources(d2x-redux PRIVATE bmread.c)
    target_link_libraries(d2x-redux PRIVATE editor ui)
endif()

if(UDP)
    target_sources(d2x-redux PRIVATE
        net_udp.c
        net_udp_socket.c
        net_udp_ui.c
        slikenet_bridge.cpp
        )
endif()

if(WIN32)
    list(APPEND EXTRA_LIBRARIES glu32 winmm ws2_32 dbghelp)
    target_link_libraries(d2x-redux PRIVATE arch_win32)
    target_sources(d2x-redux PRIVATE
        ${CMAKE_SOURCE_DIR}/arch/win32/d2x-rebirth.ico
        ${CMAKE_SOURCE_DIR}/arch/win32/d2x-rebirth.rc
        )
    if(MSVC)
        set(CMAKE_EXE_LINKER_FLAGS_DEBUG "${CMAKE_EXE_LINKER_FLAGS_DEBUG} /NODEFAULTLIB:msvcrt.lib")
endif()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        # The manifest has to be included through the .rc for compatibility with MSYS. However
        # MSVC will automatically generate a manifest using this method - which will cause a
        # collision - so we need to tell it not to.
        target_link_options(d2x-redux PRIVATE "/MANIFEST:NO")
        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            # Enable Hot Reload for debug builds
            target_link_options(${PROJECT_NAME} PRIVATE $<$<CONFIG:Debug>:/INCREMENTAL>)
            target_compile_options(${PROJECT_NAME} PRIVATE $<$<CONFIG:Debug>:/ZI>)
        endif()
    endif()

    install(FILES
        ${PROJECT_BINARY_DIR}/main/SDL.dll
        ${PROJECT_BINARY_DIR}/main/physfs.dll
        DESTINATION .)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        install(FILES ${PROJECT_BINARY_DIR}/main/zlibd1.dll DESTINATION .)
    else()
        install(FILES ${PROJECT_BINARY_DIR}/main/zlib1.dll DESTINATION .)
    endif()
    if(SDLMIXER)
        install(FILES ${PROJECT_BINARY_DIR}/main/SDL_mixer.dll DESTINATION .)
    endif()
    if(OPENGL)
        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            install(FILES ${PROJECT_BINARY_DIR}/main/glew32d.dll DESTINATION .)
        else()
            install(FILES ${PROJECT_BINARY_DIR}/main/glew32.dll DESTINATION .)
        endif()
    endif()
    if(PNG)
        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            install(FILES ${PROJECT_BINARY_DIR}/main/libpng16d.dll DESTINATION .)
        else()
            install(FILES ${PROJECT_BINARY_DIR}/main/libpng16.dll DESTINATION .)
        endif()
    endif()
endif()

if(APPLE)
    target_link_libraries(d2x-redux PRIVATE arch_cocoa)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(d2x-redux PRIVATE arch_x11)
    list(APPEND EXTRA_LIBRARIES "X11")
endif()

if(NOT WIN32)
    list(APPEND EXTRA_LIBRARIES "m")
endif()

if(OPENGL)
    find_package(OpenGL REQUIRED)
    if(DXX_USE_BUNDLED_DEPS)
        list(APPEND EXTRA_LIBRARIES ${DXX_GLEW_TARGET})
        if(TARGET OpenGL::GLX)
            list(APPEND EXTRA_LIBRARIES OpenGL::GLX)
        endif()
    else()
        find_package(GLEW REQUIRED)
        list(APPEND EXTRA_LIBRARIES GLEW::GLEW)
    endif()
    if(WIN32)
        list(APPEND EXTRA_LIBRARIES opengl32)
    endif()
endif()
if(PNG)
    if(DXX_USE_BUNDLED_DEPS)
        list(APPEND EXTRA_LIBRARIES ${DXX_PNG_TARGET})
    else()
        find_package(PNG REQUIRED)
    endif()
endif()
target_link_libraries(d2x-redux PRIVATE 2d 3d arch_sdl iff libmve maths mem misc texmap)
if(TARGET slikenet_modern)
target_link_libraries(d2x-redux PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,slikenet_modern>")
endif()
if(DXX_USE_BUNDLED_DEPS)
    target_link_libraries(d2x-redux PUBLIC ${DXX_PHYSFS_TARGET} ${DXX_SDL_TARGET})
    if(WIN32 AND DXX_USE_SDL12_COMPAT)
        target_link_libraries(d2x-redux PRIVATE thirdparty::sdlmain)
    endif()
endif()
target_link_libraries(d2x-redux PUBLIC ${OPENGL_LIBRARY} ${PNG_LIBRARY} ${EXTRA_LIBRARIES})
target_sources(d2x-redux PRIVATE vers_id.c)
install(TARGETS d2x-redux RUNTIME DESTINATION .)
if(WIN32 AND DXX_USE_BUNDLED_DEPS AND DXX_USE_SDL12_COMPAT AND TARGET SDL2)
    add_custom_command(TARGET d2x-redux POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:SDL2>"
            "$<TARGET_FILE_DIR:d2x-redux>"
        VERBATIM
    )
endif()
if(WIN32 AND DXX_USE_BUNDLED_DEPS)
    get_filename_component(_dxx_mingw_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    if(DXX_USE_SDL12_COMPAT)
        # One SDL DLL (SDL.dll, copied above): clear out the SDL2.dll/SDL3.dll chain an earlier
        # build against the toolchain's SDL left beside the program, so it can't be picked up
        add_custom_command(TARGET d2x-redux POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:d2x-redux>/SDL2.dll"
                "$<TARGET_FILE_DIR:d2x-redux>/SDL3.dll"
                "$<TARGET_FILE_DIR:d2x-redux>/libiconv-2.dll"
            VERBATIM
        )
    else()
        # SDL.dll has to be the one that matches the SDL import library the exe
        # was linked against. Newer MSYS2 ships SDL 1.2 as sdl12-compat, whose
        # SDL.dll forwards to SDL2.dll (sdl2-compat) and then SDL3.dll, and whose
        # headers call exports (SDL_calloc, ...) that the old native SDL.dll in
        # runDependencies lacks. Copy the toolchain's SDL DLLs (SDL3.dll also
        # needs libiconv-2.dll) when the import library came from there;
        # otherwise keep the vendored native SDL.dll.
        set(_dxx_sdl_dlls "${CMAKE_SOURCE_DIR}/thirdparty/runDependencies/SDL.dll")
        if(SDL_LIBRARY MATCHES "msys64" AND EXISTS "${_dxx_mingw_bin}/SDL.dll")
            set(_dxx_sdl_dlls "${_dxx_mingw_bin}/SDL.dll")
            foreach(_dxx_sdl_extra IN ITEMS SDL2.dll SDL3.dll libiconv-2.dll)
                if(EXISTS "${_dxx_mingw_bin}/${_dxx_sdl_extra}")
                    list(APPEND _dxx_sdl_dlls "${_dxx_mingw_bin}/${_dxx_sdl_extra}")
                endif()
            endforeach()
        endif()
        foreach(_dxx_sdl_dll IN LISTS _dxx_sdl_dlls)
            add_custom_command(TARGET d2x-redux POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_dxx_sdl_dll}"
                    "$<TARGET_FILE_DIR:d2x-redux>"
                VERBATIM
            )
        endforeach()
    endif()
    # Copy the MinGW runtime DLLs from the compiler that built the exe, so
    # they always match it (an older libstdc++ next to a newer-gcc exe fails
    # at startup). Fall back to the vendored copies if they aren't there.
    foreach(_dxx_runtime_dll IN ITEMS
            libgcc_s_seh-1.dll
            libstdc++-6.dll
            libwinpthread-1.dll)
        if(EXISTS "${_dxx_mingw_bin}/${_dxx_runtime_dll}")
            set(_dxx_runtime_dll_src "${_dxx_mingw_bin}/${_dxx_runtime_dll}")
        else()
            set(_dxx_runtime_dll_src "${CMAKE_SOURCE_DIR}/thirdparty/runDependencies/${_dxx_runtime_dll}")
        endif()
        add_custom_command(TARGET d2x-redux POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_dxx_runtime_dll_src}"
                "$<TARGET_FILE_DIR:d2x-redux>"
            VERBATIM
        )
    endforeach()
endif()
# 3D cockpit model and textures are loaded from assets/ next to the exe.
if(OPENGL AND EXISTS "${CMAKE_SOURCE_DIR}/assets")
    add_custom_command(TARGET d2x-redux POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:d2x-redux>/assets"
        VERBATIM
    )
endif()

# OpenVR (SteamVR) support, enabled at run time with -OpenVR. Uses the Valve
# OpenVR SDK in thirdparty/openvr. MinGW links straight against the DLL.
set(DXX_OPENVR_DIR "${CMAKE_SOURCE_DIR}/thirdparty/openvr")
if(WIN32 AND OPENGL AND EXISTS "${DXX_OPENVR_DIR}/headers/openvr.h" AND EXISTS "${DXX_OPENVR_DIR}/bin/win64/openvr_api.dll")
    target_sources(d2x-redux PRIVATE vr_openvr.cpp)
    target_compile_definitions(d2x-redux PRIVATE DXX_OPENVR)
    target_include_directories(d2x-redux PRIVATE "${DXX_OPENVR_DIR}/headers")
    target_link_libraries(d2x-redux PRIVATE "${DXX_OPENVR_DIR}/bin/win64/openvr_api.dll")
    add_custom_command(TARGET d2x-redux POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${DXX_OPENVR_DIR}/bin/win64/openvr_api.dll"
            "$<TARGET_FILE_DIR:d2x-redux>"
        VERBATIM
    )
    message(STATUS "OpenVR support: enabled (start the game with -OpenVR)")
else()
    message(STATUS "OpenVR support: not built (thirdparty/openvr missing)")
endif()
