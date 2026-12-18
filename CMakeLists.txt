cmake_minimum_required(VERSION 3.20)
project(ToyFix VERSION 0.8 LANGUAGES C CXX)

set(TOYFIX_SDL_SOURCE "" CACHE PATH "Optional path to an SDL3 source checkout")
if(TOYFIX_SDL_SOURCE)
    add_subdirectory("${TOYFIX_SDL_SOURCE}" sdl EXCLUDE_FROM_ALL)
else()
    find_package(SDL3 3.2 CONFIG REQUIRED)
endif()
set(BITGUI_GL_TARGET "30" CACHE STRING "ToyFix GLES target" FORCE)
add_subdirectory(third_party/bitgui EXCLUDE_FROM_ALL)

# Build only the headless qu3e core.
set(qu3e_build_static ON)
set(qu3e_version 1.1)
add_subdirectory(third_party/qu3e/src EXCLUDE_FROM_ALL)
target_include_directories(qu3e PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/qu3e/src")

add_subdirectory(third_party/reactphysics3d EXCLUDE_FROM_ALL)

set(BULLET_PHYSICS_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/bullet3")
file(STRINGS "${BULLET_PHYSICS_SOURCE_DIR}/VERSION" BULLET_VERSION LIMIT_COUNT 1)
foreach(component IN ITEMS LinearMath BulletCollision BulletDynamics)
    add_subdirectory("third_party/bullet3/src/${component}" EXCLUDE_FROM_ALL)
endforeach()

if(ANDROID)
    add_library(toyfix SHARED src/android_documents.cpp src/android_video_export.cpp)
    target_link_libraries(toyfix PRIVATE mediandk android EGL)
else()
    add_executable(toyfix src/video_export.cpp)
endif()
target_sources(toyfix PRIVATE
    src/main.cpp
    src/viewport_edit.cpp
    src/command_line.cpp
    src/primitive.cpp
    src/preview_state.cpp
    src/fbx_import.cpp
    src/interactive_physics.cpp
    src/interactive_ragdoll.cpp
    src/interactive_runtime.cpp
    src/interactive_rules.cpp
    src/interactive_scene.cpp
    third_party/ufbx.c
    src/material_files.cpp
    src/material.cpp
    src/project_settings.cpp
    src/multisampling.cpp
    src/renderer.cpp
    src/clip_library.cpp
    src/record_set.cpp
    src/body_settings.cpp
    src/auto_ragdoll.cpp
    src/body_editor.cpp
    src/spline.cpp
    src/sequence.cpp
    src/scene.cpp
    src/node_tracking.cpp
    src/project_collection.cpp
    src/project_archive.cpp
    src/project_recovery.cpp
    third_party/miniz/miniz.c
    src/scene_files.cpp
    src/scene_stage.cpp
    src/shader_source.cpp
    src/skin.cpp
    src/shader_inspector.cpp
    src/shader_effect.cpp
    src/timeline.cpp
    src/viewport_camera.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(toyfix PRIVATE src/linux_scene_picker.cpp)
endif()
target_compile_features(toyfix PRIVATE cxx_std_17)
target_include_directories(toyfix PRIVATE "${BULLET_PHYSICS_SOURCE_DIR}/src")
target_link_libraries(toyfix PRIVATE bitgui::bitgui SDL3::SDL3 OpenGLES::GLES3 qu3e ReactPhysics3D::reactphysics3d
    BulletDynamics BulletCollision LinearMath)
add_subdirectory("../plague-scheme" plague-scheme EXCLUDE_FROM_ALL)
target_sources(toyfix PRIVATE src/scheme_session.c src/project_language.cpp src/project_script.cpp src/behavior.cpp)
target_link_libraries(toyfix PRIVATE plague_scheme_embed)
target_compile_definitions(toyfix PRIVATE TOYFIX_WITH_SCHEME)

foreach(preset IN ITEMS ochre.mat slate.mat scanlines.mat scanlines.shader)
    configure_file("materials/${preset}" "materials/${preset}" COPYONLY)
endforeach()
foreach(template IN ITEMS
        empty.toyfix studio-stool.toyfix studio-stool.toyfix.mat
        zombie.toyfix zombie.toyfix.mat zombie.toyfix.images zombie.toyfix.inter zombie.toyfix.animation.yaml
        startup-chair.toyfix startup-chair.toyfix.shaders startup-chair.toyfix.inter startup-chair.toyfix.animation.yaml
        looks/tv-noise.shader crt-test-card.shader crt-signal.shader)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:toyfix>/templates/${template}"
        INPUT "${CMAKE_CURRENT_SOURCE_DIR}/examples/${template}")
endforeach()
configure_file(examples/textures/ragdoll-zombie.ppm templates/textures/ragdoll-zombie.ppm COPYONLY)
configure_file(examples/textures/zombie-diffuse.ppm templates/textures/zombie-diffuse.ppm COPYONLY)
configure_file(examples/textures/peeling-paint.ppm templates/textures/peeling-paint.ppm COPYONLY)
configure_file(examples/textures/peeling-paint.ppm textures/peeling-paint.ppm COPYONLY)
configure_file(examples/textures/zombie-diffuse.ppm textures/zombie-diffuse.ppm COPYONLY)
file(GENERATE OUTPUT "$<TARGET_FILE_DIR:toyfix>/render_video.py"
    INPUT "${CMAKE_CURRENT_SOURCE_DIR}/render_video.py")
file(GLOB TOYFIX_BDF_FONTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fonts/*.bdf")
foreach(font IN LISTS TOYFIX_BDF_FONTS)
    get_filename_component(font_name "${font}" NAME)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:toyfix>/fonts/${font_name}" INPUT "${font}")
endforeach()
if(WIN32)
    set_target_properties(toyfix PROPERTIES WIN32_EXECUTABLE TRUE)
    target_sources(toyfix PRIVATE src/windows_crash_report.cpp src/windows_scene_dialog.cpp)
    target_link_libraries(toyfix PRIVATE dbghelp shell32 ole32 uuid)
    if(MSVC OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
            target_compile_options(toyfix PRIVATE -g -gcodeview)
        else()
            target_compile_options(toyfix PRIVATE /Zi)
        endif()
        target_link_options(toyfix PRIVATE "LINKER:/DEBUG:FULL" "LINKER:/OPT:REF" "LINKER:/OPT:ICF")
    endif()
endif()
if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET toyfix POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL3::SDL3-shared> $<TARGET_FILE_DIR:toyfix>)
endif()
