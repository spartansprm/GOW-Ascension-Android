/*
 * test_iso_vfs <image.iso>: the ISO-backed VFS through the plain libc calls
 * the runtime makes (this binary is linked with the same --wrap flags as the
 * game). The image comes from make_test_iso.py; its file bytes follow
 * content() there.
 */
#include "ps3emu/iso_vfs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static unsigned char expect(const char* name, long i)
{
    unsigned seed = 0;
    for (const char* p = name; *p; p++) seed += (unsigned char)*p;
    return (unsigned char)((seed & 0xFF) + i * 7 + (i >> 11));
}

static int same(const char* name, const unsigned char* b, long off, long n)
{
    for (long i = 0; i < n; i++) if (b[i] != expect(name, off + i)) return 0;
    return 1;
}

static void run(const char* iso, int joliet)
{
    int fd = open(iso, O_RDONLY);
    CHECK(fd >= 0);
    CHECK(ps3_iso_mount(fd, "/ps3iso/") == 0);
    CHECK(ps3_iso_files() == 5 && ps3_iso_dirs() == 5);

    /* stat: files, directories, case, "..", misses */
    struct stat st;
    CHECK(stat("/ps3iso", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(stat("/ps3iso/PS3_GAME/USRDIR/EBOOT.BIN", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 5000);
    CHECK(stat("/ps3iso/ps3_game/usrdir/eboot.bin", &st) == 0);
    CHECK(stat("/ps3iso//PS3_GAME/./USRDIR/../PARAM.SFO", &st) == 0 && st.st_size == 1500);
    CHECK(stat("/ps3iso/PS3_GAME/USRDIR/data/Level01.psarc", &st) == 0 && st.st_size == 3 * 2048 + 123);
    CHECK(stat("/ps3iso/PS3_GAME/nope", &st) == -1 && errno == ENOENT);
    CHECK(stat("/ps3isox", &st) == -1);                     /* not the mount: libc's answer */
    CHECK(access("/ps3iso/PS3_DISC.SFB", R_OK) == 0);
    CHECK(access("/ps3iso/PS3_DISC.SFB", W_OK) == -1 && errno == EROFS);

    /* open/read/lseek/pread/fstat across the two extents */
    int f = open("/ps3iso/PS3_GAME/USRDIR/data/Level01.psarc", O_RDONLY);
    CHECK(f >= 0);
    CHECK(fstat(f, &st) == 0 && st.st_size == 3 * 2048 + 123);
    static unsigned char buf[8192];
    CHECK(read(f, buf, sizeof buf) == 3 * 2048 + 123 && same("Level01.psarc", buf, 0, 3 * 2048 + 123));
    CHECK(read(f, buf, 10) == 0);
    CHECK(lseek(f, 4000, SEEK_SET) == 4000);
    CHECK(read(f, buf, 300) == 300 && same("Level01.psarc", buf, 4000, 300));   /* crosses extent 1 -> 2 */
    CHECK(lseek(f, -10, SEEK_END) == 3 * 2048 + 113);
    CHECK(pread(f, buf, 100, 4090) == 100 && same("Level01.psarc", buf, 4090, 100));
    CHECK(close(f) == 0);
    CHECK(open("/ps3iso/PS3_GAME/USRDIR/EBOOT.BIN", O_RDWR) == -1 && errno == EROFS);
    CHECK(open("/ps3iso/PS3_GAME/new.dat", O_WRONLY | O_CREAT, 0644) == -1 && errno == EROFS);
    CHECK(open("/ps3iso/PS3_GAME", O_RDONLY) == -1 && errno == EISDIR);
    f = open("/ps3iso/PS3_GAME/USRDIR/data/empty.bin", O_RDONLY);
    CHECK(f >= 0 && read(f, buf, 10) == 0);
    close(f);

    /* FILE*: fopen, and fdopen over an image descriptor (ppu_fs's route) */
    FILE* fp = fopen("/ps3iso/PS3_GAME/PARAM.SFO", "rb");
    CHECK(fp != NULL);
    if (fp) {
        CHECK(fread(buf, 1, 2000, fp) == 1500 && same("PARAM.SFO", buf, 0, 1500));
        CHECK(fseeko(fp, 0, SEEK_END) == 0 && ftello(fp) == 1500);
        CHECK(fileno(fp) >= 0 && fstat(fileno(fp), &st) == 0 && st.st_size == 1500);
        CHECK(fclose(fp) == 0);
    }
    CHECK(fopen("/ps3iso/PS3_GAME/PARAM.SFO", "wb") == NULL && errno == EROFS);
    f = open("/ps3iso/PS3_GAME/USRDIR/EBOOT.BIN", O_RDONLY);
    fp = f >= 0 ? fdopen(f, "rb") : NULL;
    CHECK(fp != NULL);
    if (fp) {
        CHECK(fseeko(fp, 4096, SEEK_SET) == 0 && fread(buf, 1, 904, fp) == 904 && same("EBOOT.BIN", buf, 4096, 904));
        fclose(fp);
    }

    /* directories */
    DIR* d = opendir("/ps3iso/PS3_GAME/USRDIR");
    CHECK(d != NULL);
    if (d) {
        int n = 0, data = 0, movies = 0, eboot = 0;
        struct dirent* e;
        while ((e = readdir(d)) != NULL) {
            n++;
            if (!strcmp(e->d_name, joliet ? "data" : "DATA")) data = e->d_type == DT_DIR;
            if (!strcmp(e->d_name, joliet ? "movies" : "MOVIES")) movies = e->d_type == DT_DIR;
            if (!strcmp(e->d_name, "EBOOT.BIN")) eboot = e->d_type == DT_REG;
        }
        CHECK(n == 5 && data && movies && eboot);      /* ".", "..", 3 entries */
        rewinddir(d);
        CHECK(readdir(d) != NULL);
        CHECK(closedir(d) == 0);
    }
    d = opendir("/ps3iso/PS3_GAME/USRDIR/movies");
    if (d) { int n = 0; while (readdir(d)) n++; CHECK(n == 2); closedir(d); } else CHECK(0);
    CHECK(opendir("/ps3iso/PS3_DISC.SFB") == NULL && errno == ENOTDIR);

    /* everything else is still the host's */
    char tmp[] = "/tmp/iso_vfs_XXXXXX";
    int h = mkstemp(tmp);
    CHECK(h >= 0 && write(h, "host", 4) == 4);
    CHECK(lseek(h, 0, SEEK_SET) == 0 && read(h, buf, 4) == 4 && !memcmp(buf, "host", 4));
    close(h);
    fp = fopen(tmp, "r");
    CHECK(fp && fread(buf, 1, 4, fp) == 4);
    if (fp) fclose(fp);
    unlink(tmp);
    d = opendir("/");
    CHECK(d && readdir(d));
    if (d) closedir(d);
}

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: test_iso_vfs joliet.iso plain.iso\n"); return 2; }
    run(argv[1], 1);
    run(argv[2], 0);
    CHECK(ps3_iso_mount(open("/dev/null", O_RDONLY), "/ps3iso") == -1);
    struct stat st;
    CHECK(stat("/ps3iso/PS3_DISC.SFB", &st) == -1);     /* nothing mounted any more */
    if (fails) { fprintf(stderr, "test_iso_vfs: %d failure(s)\n", fails); return 1; }
    printf("test_iso_vfs: OK\n");
    return 0;
}
