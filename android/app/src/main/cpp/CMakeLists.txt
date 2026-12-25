# gowa-android: the app's native side.
#   libgowa_jni.so   JNI for RuntimeService / GameActivity + the launcher
#   libps3smoke.so   ps3kit's boot-smoke title: the runtime self-test
#   libps3host.so    ps3kit's host harness: Vulkan scenes in the app's window
# The game itself (libgowa.so) is built separately from the user's own lifted
# sources and staged into the APK by app/build.gradle (-PgowaGameDir).
cmake_minimum_required(VERSION 3.22.1)
project(gowa_android LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

get_filename_component(GOWA_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)

add_library(gowa_jni SHARED gowa_jni.cpp gowa_launch.cpp)
target_link_libraries(gowa_jni PRIVATE log dl android)
target_link_options(gowa_jni PRIVATE "-Wl,-z,max-page-size=16384")

# The runtime and its self-test. PS3RECOMP_IO_HOST is forced on for Android
# by ps3kit itself (no SDL in the runtime).
add_subdirectory("${GOWA_REPO}/ps3kit" "${CMAKE_BINARY_DIR}/ps3kit" EXCLUDE_FROM_ALL)
add_dependencies(gowa_jni ps3recomp_boot_smoke ps3recomp_host)
