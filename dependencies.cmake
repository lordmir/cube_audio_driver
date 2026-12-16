include(FetchContent)

function(InstallDependencies)
    if(TARGET yaml-cpp::yaml-cpp)
        return()
    endif()
    if(NOT INSTALL_DEPS)
        find_package(yaml-cpp CONFIG REQUIRED)
        return()
    endif()

    FetchContent_Declare(yaml-cpp
        GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
        GIT_TAG 56e3bb550c91fd7005566f19c079cb7a503223cf
        EXCLUDE_FROM_ALL
    )
    set(YAML_CPP_BUILD_TESTS OFF)
    set(YAML_CPP_BUILD_TOOLS OFF)
    set(YAML_BUILD_SHARED_LIBS OFF)
    set(YAML_CPP_INSTALL OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    FetchContent_MakeAvailable(yaml-cpp)
endfunction()

function(InstallPlayerDependencies)
    if(EMSCRIPTEN)
        set(sdl_target SDL3::SDL3)
    else()
        set(sdl_target SDL3::SDL3-shared)
    endif()
    if(TARGET ${sdl_target})
        return()
    endif()
    if(NOT INSTALL_DEPS)
        find_package(SDL3 3.2 CONFIG REQUIRED)
        if(NOT TARGET ${sdl_target})
            message(FATAL_ERROR "The player requires ${sdl_target}")
        endif()
        return()
    endif()

    # Match landstalker_engine. Only the test player depends on SDL.
    FetchContent_Declare(sdl3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG b31c4b70b3031dc4eb873612d65595a31b439a30
        EXCLUDE_FROM_ALL
    )
    if(EMSCRIPTEN)
        set(SDL_SHARED OFF)
        set(SDL_STATIC ON)
    else()
        set(SDL_SHARED ON)
        set(SDL_STATIC OFF)
    endif()
    set(SDL_TEST_LIBRARY OFF)
    set(SDL_UNIX_CONSOLE_BUILD ON)
    set(SDL_VIDEO OFF)
    set(SDL_RENDER OFF)
    set(SDL_GPU OFF)
    set(SDL_CAMERA OFF)
    set(SDL_DIALOG OFF)
    FetchContent_MakeAvailable(sdl3)
    if(NOT EMSCRIPTEN AND NOT WIN32)
        set_target_properties(SDL3-shared PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
endfunction()
