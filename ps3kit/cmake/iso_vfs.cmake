# gowa-android: the disc read straight from an ISO image (vfs/iso_vfs.c).
# ps3_iso_vfs_link(<target>) adds the VFS to a target and routes the target's
# file calls through it with the linker's --wrap. Only for a final link (an
# executable or a shared library), not for a static library.
set(PS3_ISO_VFS_DIR "${CMAKE_CURRENT_LIST_DIR}/../vfs")
set(PS3_ISO_VFS_WRAPPED open stat lstat fstat access opendir readdir closedir rewinddir
                        read pread lseek close fopen fdopen fileno
                        __open_2 __read_chk __pread_chk)

function(ps3_iso_vfs_link target)
    target_sources(${target} PRIVATE "${PS3_ISO_VFS_DIR}/iso_vfs.c")
    set(flags "")
    foreach(fn IN LISTS PS3_ISO_VFS_WRAPPED)
        list(APPEND flags "-Wl,--wrap=${fn}")
    endforeach()
    target_link_options(${target} PRIVATE ${flags})
endfunction()
