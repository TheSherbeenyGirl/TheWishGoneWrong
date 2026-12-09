cmake_minimum_required(VERSION 3.16)

project(TheWishGoneWrong LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build optimized by default; an unoptimized build makes the live AR loop lag.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(OpenGL REQUIRED)
find_package(glfw3 REQUIRED)
find_package(glm REQUIRED)
find_package(assimp REQUIRED)
find_package(OpenCV REQUIRED)
find_package(ALSA REQUIRED)

add_executable(model_viewer
    src/model_viewer.cpp
    src/gfx.cpp
    src/ui.cpp
    src/particles.cpp
    src/gestures.cpp
    src/portals.cpp
    src/rich_game.cpp src/cutie_game.cpp src/audio.cpp
    src/spell_game.cpp
    src/glad.c
)

target_include_directories(model_viewer PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${OpenCV_INCLUDE_DIRS}
)

target_link_libraries(model_viewer PRIVATE
    OpenGL::GL
    glfw
    glm::glm
    assimp::assimp
    ${OpenCV_LIBS}
    ALSA::ALSA
)

# Audio the game cannot decode directly (M4A / MP3 / FLAC) is converted to
# Ogg Vorbis next to the original on every build (only when the source is
# newer; originals are never touched). Needs ffmpeg with libvorbis at build
# time only; without it the build still succeeds and the game reports the
# unconverted files at start-up. See tools/convert_audio.sh.
add_custom_target(convert_audio ALL
    COMMAND sh ${PROJECT_SOURCE_DIR}/tools/convert_audio.sh ${PROJECT_SOURCE_DIR}/assets/audio
    COMMENT "Converting M4A/MP3/FLAC audio to Ogg Vorbis (originals kept)"
    VERBATIM)

# Gesture logic tests (no window or GPU needed): ctest, or ./gesture_tests
add_executable(gesture_tests tests/gesture_tests.cpp src/gestures.cpp)
target_include_directories(gesture_tests PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(gesture_tests PRIVATE glm::glm)
enable_testing()
add_test(NAME gesture_tests COMMAND gesture_tests)

# AudioManager tests (no window needed; protection checks need an audio output)
find_package(Threads REQUIRED)
add_executable(audio_tests tests/audio_tests.cpp src/audio.cpp)
target_include_directories(audio_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(audio_tests PRIVATE ALSA::ALSA Threads::Threads)
add_test(NAME audio_tests COMMAND audio_tests)
