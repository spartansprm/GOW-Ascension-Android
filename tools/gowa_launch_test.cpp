/* gowa-android: the app's launcher (android/app/src/main/cpp/gowa_launch.cpp)
 * on a desktop host, so its dlopen + gowa_boot_main path runs under qemu in CI:
 *
 *   gowa_launch_test <library.so> <log file> <title args...>
 */
#include <stdio.h>
#include "gowa_launch.h"

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <library.so> <log> [args...]\n", argv[0]); return 2; }
    const char* env[] = { "GOWA_LAUNCH_TEST=1", nullptr };
    /* argv for the title: its own name, then the rest. */
    argv[2] = argv[1];
    return gowa_run_library(argv[1], argc - 2, argv + 2, env, nullptr, nullptr);
}
