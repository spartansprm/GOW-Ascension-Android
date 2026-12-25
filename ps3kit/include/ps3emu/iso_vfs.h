/*
 * gowa-android: a read-only disc image (ISO 9660, Joliet names when present)
 * served as a directory tree, so a title reads its disc straight from the
 * player's .iso without extracting it.
 *
 * The image is mounted at a path that does not exist on the host (default
 * "/ps3iso"); PS3_VFS_ROOT points there. Every file call of the runtime goes
 * through the linker's --wrap (see iso_vfs.c and the game's CMakeLists): a
 * path under the mount point is answered from the image, anything else falls
 * through to libc unchanged.
 *
 * Mounting: ps3_iso_mount(fd, mount) explicitly, or lazily from the
 * environment on the first file call:
 *   PS3_VFS_ISO_FD=<fd>      an open, readable descriptor of the image
 *   PS3_VFS_ISO=<path>       or its path
 *   PS3_VFS_ISO_MOUNT=<dir>  the mount point (default /ps3iso)
 */
#ifndef PS3EMU_ISO_VFS_H
#define PS3EMU_ISO_VFS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Reads the image's directory tree. The descriptor stays owned by the VFS.
 * 0 on success, -1 (with a reason on stderr) when it is not an ISO 9660
 * image. Mounting again replaces the previous image. */
int ps3_iso_mount(int fd, const char* mount_point);

/* Files and directories in the mounted image (0 when none). */
uint32_t ps3_iso_files(void);
uint32_t ps3_iso_dirs(void);

#ifdef __cplusplus
}
#endif

#endif
