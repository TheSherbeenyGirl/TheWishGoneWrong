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
