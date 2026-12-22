cmake_minimum_required(VERSION 3.21...3.31)
set(CMAKE_OSX_ARCHITECTURES arm64)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(CMAKE_OSX_DEPLOYMENT_TARGET 15.0)
else()
    set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0)
endif()
project(FPS120 LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(metal_cpp
    URL https://codeload.github.com/apple/metal-cpp/zip/8cdde68ae36a636c84cbb48ebcbc8f3b60251ea0
    URL_HASH SHA256=296c6600c7fc6cef5bdb9bed7f99c23bf6b78560a4cc32edddfbf3352ad8423b)
FetchContent_MakeAvailable(metal_cpp)

add_library(FPS120 SHARED)
target_compile_features(FPS120 PRIVATE cxx_std_23)
target_compile_options(FPS120 PRIVATE -fblocks -fvisibility=hidden -Wno-deprecated-declarations)
target_include_directories(FPS120 SYSTEM PRIVATE "${metal_cpp_SOURCE_DIR}")
target_link_libraries(FPS120 PRIVATE objc "-framework Metal" "-framework QuartzCore" "-framework CoreFoundation")

if(IOS)
    target_sources(FPS120 PRIVATE src/ios.cpp src/renderer.cpp)
    target_link_libraries(FPS120 PRIVATE "-framework UIKit" "-framework OpenGLES" "-framework CoreVideo"
        "-framework CoreGraphics" "-framework Foundation")
    set_target_properties(FPS120 PROPERTIES SUFFIX ".ios.dylib")
else()
    target_sources(FPS120 PRIVATE src/mac.cpp)
    target_link_libraries(FPS120 PRIVATE "-framework Cocoa" "-framework OpenGL" "-framework IOSurface")
endif()

set_target_properties(FPS120 PROPERTIES PREFIX "" OUTPUT_NAME "decks.120fps" CXX_EXTENSIONS OFF)
add_custom_target(package_mod ALL
    COMMAND geode package new "${CMAKE_CURRENT_SOURCE_DIR}" -b "$<TARGET_FILE:FPS120>" -o decks.120fps.geode
    DEPENDS FPS120 VERBATIM)
