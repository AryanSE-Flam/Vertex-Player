cmake_minimum_required(VERSION 3.22.1)

project("vertexplayer" C)

# Platform-independent code (header reader, JSON reader, H.264/HEVC and IVF helpers) is kept in its own
# list so the host test in vertex-player/host-test can build exactly the same files.
set(VERTEX_PORTABLE_SRC
        vrt.c
        json.c
        annexb.c
        ivf.c
)

add_library(${CMAKE_PROJECT_NAME} SHARED
        ${VERTEX_PORTABLE_SRC}
        sokol_impl.c
        renderer.c
        player.c
        jni_bridge.c
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_compile_options(${CMAKE_PROJECT_NAME} PRIVATE -Wall -Wextra -Wno-unused-parameter)
# Lets newer NDK calls be used behind __builtin_available on older Android (minSdk 26).
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE __ANDROID_UNAVAILABLE_SYMBOLS_ARE_WEAK__)

target_link_libraries(${CMAKE_PROJECT_NAME}
        android
        log
        mediandk
        GLESv3
        EGL
)
