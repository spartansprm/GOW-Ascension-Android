/*
 * gowa-android: the title's disc read straight from an ISO 9660 image.
 * See include/ps3emu/iso_vfs.h.
 *
 * Linked with
 *   -Wl,--wrap=open,--wrap=stat,--wrap=lstat,--wrap=fstat,--wrap=access,
 *   --wrap=opendir,--wrap=readdir,--wrap=closedir,--wrap=rewinddir,
 *   --wrap=read,--wrap=pread,--wrap=lseek,--wrap=close,--wrap=fopen,
 *   --wrap=fdopen,--wrap=fileno
 * (PS3_ISO_VFS_WRAP_FLAGS in ps3kit/cmake/iso_vfs.cmake), every reference to
 * those calls in the objects of that link reaches the __wrap_ functions below.
 * A path under the mount point, or a descriptor / DIR* / FILE* this file
 * handed out, is served from the image; everything else goes to libc
 * (__real_) untouched.
 *
 * The image is read-only: an open for writing answers EROFS. Directory trees
 * are read once at mount. Files larger than 4 GiB (multi-extent records) are
 * supported. Names compare without case, since a plain ISO 9660 tree stores
 * them in upper case; Joliet names (original case) are used when present.
 */
#define _GNU_SOURCE
#include "ps3emu/iso_vfs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

int            __real_open(const char* path, int flags, ...);
int            __real_stat(const char* path, struct stat* st);
int            __real_lstat(const char* path, struct stat* st);
int            __real_fstat(int fd, struct stat* st);
int            __real_access(const char* path, int mode);
DIR*           __real_opendir(const char* path);
struct dirent* __real_readdir(DIR* d);
int            __real_closedir(DIR* d);
void           __real_rewinddir(DIR* d);
ssize_t        __real_read(int fd, void* buf, size_t n);
ssize_t        __real_pread(int fd, void* buf, size_t n, off_t off);
off_t          __real_lseek(int fd, off_t off, int whence);
int            __real_close(int fd);
FILE*          __real_fopen(const char* path, const char* mode);
FILE*          __real_fdopen(int fd, const char* mode);
int            __real_fileno(FILE* f);

#define ISO_SECTOR    2048u
#define ISO_FD_BASE   (1 << 28)      /* far above any real descriptor */
#define ISO_MAX_OPEN  512
#define ISO_MAX_DIRS  64
#define ISO_MAX_NODES (4u << 20)

typedef struct { uint32_t lba; uint32_t len; } iso_extent;

typedef struct {
    char*    name;
    int32_t  parent, first_child, last_child, next;
    uint8_t  dir;
    uint64_t size;
    uint32_t ext_first, ext_count;   /* into s_ext */
} iso_node;

static struct {
    int         fd;                  /* -1: nothing mounted */
    char        mount[512];
    size_t      mount_len;
    iso_node*   node;
    uint32_t    nodes, node_cap;
    iso_extent* ext;
    uint32_t    exts, ext_cap;
    uint32_t    files, dirs;
} s_iso = { .fd = -1 };

typedef struct {
    int             used;
    int32_t         node;
    uint64_t        pos;
    FILE*           fp;              /* a FILE* over this handle, for fileno */
    pthread_mutex_t lock;
} iso_handle;

typedef struct {
    uint32_t      magic;
    int32_t       node, cursor;
    int           dots;              /* "." and ".." still to hand out */
    struct dirent ent;
} iso_dir;
#define ISO_DIR_MAGIC 0x49534F44u

static iso_handle      s_h[ISO_MAX_OPEN];
static iso_dir*        s_dirs[ISO_MAX_DIRS];
static pthread_mutex_t s_tab_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t  s_env_once = PTHREAD_ONCE_INIT;

/* ---- reading the image ---- */

static int iso_read_at(uint64_t off, void* buf, size_t n)
{
    uint8_t* p = (uint8_t*)buf;
    while (n) {
        ssize_t r = __real_pread(s_iso.fd, p, n, (off_t)off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r; off += (uint64_t)r; n -= (size_t)r;
    }
    return 0;
}

static int32_t node_add(const char* name, int32_t parent, int dir)
{
    if (s_iso.nodes >= ISO_MAX_NODES) return -1;
    if (s_iso.nodes == s_iso.node_cap) {
        uint32_t cap = s_iso.node_cap ? s_iso.node_cap * 2u : 1024u;
        iso_node* n = (iso_node*)realloc(s_iso.node, cap * sizeof *n);
        if (!n) return -1;
        s_iso.node = n; s_iso.node_cap = cap;
    }
    const int32_t id = (int32_t)s_iso.nodes++;
    iso_node* n = &s_iso.node[id];
    memset(n, 0, sizeof *n);
    n->name = strdup(name);
    n->parent = parent; n->first_child = n->last_child = n->next = -1;
    n->dir = (uint8_t)(dir != 0);
    if (parent >= 0) {
        iso_node* p = &s_iso.node[parent];
        if (p->last_child >= 0) s_iso.node[p->last_child].next = id;
        else p->first_child = id;
        p->last_child = id;
    }
    if (dir) s_iso.dirs++; else s_iso.files++;
    return id;
}

static int ext_add(int32_t id, uint32_t lba, uint32_t len)
{
    if (s_iso.exts == s_iso.ext_cap) {
        uint32_t cap = s_iso.ext_cap ? s_iso.ext_cap * 2u : 1024u;
        iso_extent* e = (iso_extent*)realloc(s_iso.ext, cap * sizeof *e);
        if (!e) return -1;
        s_iso.ext = e; s_iso.ext_cap = cap;
    }
    iso_node* n = &s_iso.node[id];
    /* A node's extents are contiguous in s_ext: multi-extent records follow
     * each other in their directory, and are read before the next record. */
    if (!n->ext_count) n->ext_first = s_iso.exts;
    s_iso.ext[s_iso.exts++] = (iso_extent){ lba, len };
    n->ext_count++;
    n->size += len;
    return 0;
}

static uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* A record's name as UTF-8: Joliet UCS-2 big-endian, else ASCII; the ";1"
 * version and a bare trailing dot go. */
static void rec_name(const uint8_t* id, uint32_t n, int joliet, char* out, size_t cap)
{
    size_t o = 0;
    if (joliet) {
        for (uint32_t i = 0; i + 1 < n && o + 4 < cap; i += 2) {
            const uint32_t c = (uint32_t)id[i] << 8 | id[i + 1];
            if (c < 0x80) out[o++] = (char)c;
            else if (c < 0x800) { out[o++] = (char)(0xC0 | c >> 6); out[o++] = (char)(0x80 | (c & 0x3F)); }
            else { out[o++] = (char)(0xE0 | c >> 12); out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
                   out[o++] = (char)(0x80 | (c & 0x3F)); }
        }
    } else {
        for (uint32_t i = 0; i < n && o + 1 < cap; i++) out[o++] = (char)id[i];
    }
    out[o] = 0;
    char* semi = strrchr(out, ';');
    if (semi) *semi = 0;
    o = strlen(out);
    if (o > 1 && out[o - 1] == '.') out[o - 1] = 0;
}

static int read_dir_tree(uint32_t root_lba, uint32_t root_len, int joliet)
{
    if (node_add("", -1, 1) != 0) return -1;
    /* The directories still to read: node id + extent, breadth first. */
    typedef struct { int32_t id; uint32_t lba, len; } pending;
    uint32_t cap = 256, head = 0, tail = 0;
    pending* q = (pending*)malloc(cap * sizeof *q);
    if (!q) return -1;
    q[tail++] = (pending){ 0, root_lba, root_len };
    uint8_t* buf = NULL;
    size_t buf_cap = 0;
    int rc = 0;
    while (head < tail && rc == 0) {
        const pending d = q[head++];
        if (d.len > (64u << 20)) { rc = -1; break; }          /* not a directory */
        const size_t bytes = ((size_t)d.len + ISO_SECTOR - 1) / ISO_SECTOR * ISO_SECTOR;
        if (bytes > buf_cap) {
            uint8_t* b = (uint8_t*)realloc(buf, bytes);
            if (!b) { rc = -1; break; }
            buf = b; buf_cap = bytes;
        }
        if (iso_read_at((uint64_t)d.lba * ISO_SECTOR, buf, bytes)) { rc = -1; break; }
        int32_t multi = -1;                  /* the node a multi-extent run continues */
        for (size_t i = 0; i < d.len;) {
            const uint32_t rl = buf[i];
            if (rl == 0) { i = (i / ISO_SECTOR + 1) * ISO_SECTOR; continue; }  /* sector padding */
            if (rl < 34 || i + rl > bytes) break;
            const uint8_t* r = buf + i;
            i += rl;
            const uint32_t nl = r[32];
            if (33u + nl > rl) continue;
            if (nl == 1 && (r[33] == 0 || r[33] == 1)) continue;        /* "." and ".." */
            const uint32_t lba = le32(r + 2), len = le32(r + 10);
            const uint8_t flags = r[25];
            const int is_dir = (flags & 2) != 0;
            char name[768];
            rec_name(r + 33, nl, joliet, name, sizeof name);
            if (!name[0]) continue;
            int32_t id;
            if (multi >= 0 && !is_dir && strcmp(s_iso.node[multi].name, name) == 0) {
                id = multi;
            } else {
                id = node_add(name, d.id, is_dir);
                if (id < 0) { rc = -1; break; }
            }
            if (is_dir) {
                if (tail == cap) {
                    pending* nq = (pending*)realloc(q, (cap *= 2) * sizeof *q);
                    if (!nq) { rc = -1; break; }
                    q = nq;
                }
                q[tail++] = (pending){ id, lba, len };
                multi = -1;
            } else {
                if (ext_add(id, lba, len)) { rc = -1; break; }
                multi = (flags & 0x80) ? id : -1;
            }
        }
    }
    free(buf);
    free(q);
    return rc;
}

static void iso_unmount(void)
{
    for (uint32_t i = 0; i < s_iso.nodes; i++) free(s_iso.node[i].name);
    free(s_iso.node); free(s_iso.ext);
    if (s_iso.fd >= 0) __real_close(s_iso.fd);
    const int keep = -1;
    memset(&s_iso, 0, sizeof s_iso);
    s_iso.fd = keep;
}

int ps3_iso_mount(int fd, const char* mount_point)
{
    iso_unmount();
    if (fd < 0) return -1;
    s_iso.fd = fd;
    uint8_t vd[ISO_SECTOR];
    uint32_t root_lba = 0, root_len = 0, j_lba = 0, j_len = 0;
    int have = 0;
    for (uint32_t s = 16; s < 64; s++) {
        if (iso_read_at((uint64_t)s * ISO_SECTOR, vd, sizeof vd) || memcmp(vd + 1, "CD001", 5) != 0) break;
        if (vd[0] == 255) break;                                 /* terminator */
        const uint8_t* root = vd + 156;
        if (vd[0] == 1) { root_lba = le32(root + 2); root_len = le32(root + 10); have = 1; }
        if (vd[0] == 2 && vd[88] == '%' && vd[89] == '/' &&
            (vd[90] == '@' || vd[90] == 'C' || vd[90] == 'E')) { j_lba = le32(root + 2); j_len = le32(root + 10); }
    }
    if (!have) {
        fprintf(stderr, "[iso] not an ISO 9660 image (no primary volume descriptor)\n");
        iso_unmount();
        return -1;
    }
    const int joliet = j_lba != 0;
    if (read_dir_tree(joliet ? j_lba : root_lba, joliet ? j_len : root_len, joliet) != 0) {
        fprintf(stderr, "[iso] the directory tree could not be read\n");
        iso_unmount();
        s_iso.fd = -1;
        return -1;
    }
    snprintf(s_iso.mount, sizeof s_iso.mount, "%s", mount_point && *mount_point ? mount_point : "/ps3iso");
    s_iso.mount_len = strlen(s_iso.mount);
    while (s_iso.mount_len > 1 && s_iso.mount[s_iso.mount_len - 1] == '/') s_iso.mount[--s_iso.mount_len] = 0;
    fprintf(stderr, "[iso] mounted at %s: %u files, %u directories (%s names)\n",
            s_iso.mount, s_iso.files, s_iso.dirs, joliet ? "Joliet" : "ISO 9660");
    return 0;
}

uint32_t ps3_iso_files(void) { return s_iso.files; }
uint32_t ps3_iso_dirs(void)  { return s_iso.dirs; }

static void iso_env_mount(void)
{
    const char* mnt = getenv("PS3_VFS_ISO_MOUNT");
    const char* fds = getenv("PS3_VFS_ISO_FD");
    const char* path = getenv("PS3_VFS_ISO");
    int fd = -1;
    if (fds && *fds) fd = atoi(fds);
    else if (path && *path) {
        fd = __real_open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) fprintf(stderr, "[iso] cannot open %s: %s\n", path, strerror(errno));
    }
    if (fd >= 0) ps3_iso_mount(fd, mnt);
}

/* ---- paths ---- */

/* The node a host path names, -1 when it is under the mount point but not in
 * the image, -2 when it is not under the mount point at all. */
static int32_t iso_lookup(const char* path)
{
    pthread_once(&s_env_once, iso_env_mount);
    if (s_iso.fd < 0 || !path || !s_iso.nodes) return -2;
    if (strncmp(path, s_iso.mount, s_iso.mount_len) != 0) return -2;
    const char* p = path + s_iso.mount_len;
    if (*p && *p != '/') return -2;                     /* "/ps3isox" */
    int32_t cur = 0;
    char comp[768];
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        size_t n = 0;
        while (p[n] && p[n] != '/') n++;
        if (n >= sizeof comp) return -1;
        memcpy(comp, p, n); comp[n] = 0;
        p += n;
        if (n == 1 && comp[0] == '.') continue;
        if (n == 2 && comp[0] == '.' && comp[1] == '.') { if (s_iso.node[cur].parent >= 0) cur = s_iso.node[cur].parent; continue; }
        if (!s_iso.node[cur].dir) return -1;
        int32_t c = s_iso.node[cur].first_child;
        while (c >= 0 && strcasecmp(s_iso.node[c].name, comp) != 0) c = s_iso.node[c].next;
        if (c < 0) return -1;
        cur = c;
    }
    return cur;
}

static void iso_fill_stat(int32_t id, struct stat* st)
{
    const iso_node* n = &s_iso.node[id];
    memset(st, 0, sizeof *st);
    st->st_mode = n->dir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
    st->st_nlink = 1;
    st->st_size = n->dir ? ISO_SECTOR : (off_t)n->size;
    st->st_blksize = ISO_SECTOR;
    st->st_blocks = (blkcnt_t)((n->size + 511) / 512);
    st->st_ino = (ino_t)id + 1;
}

/* Bytes of a file at off, through its extents. */
static ssize_t iso_file_read(int32_t id, uint64_t off, void* buf, size_t n)
{
    const iso_node* f = &s_iso.node[id];
    if (off >= f->size) return 0;
    if (n > f->size - off) n = (size_t)(f->size - off);
    size_t done = 0;
    uint64_t base = 0;
    for (uint32_t e = 0; e < f->ext_count && done < n; e++) {
        const iso_extent x = s_iso.ext[f->ext_first + e];
        const uint64_t pos = off + done;
        if (pos < base + x.len) {
            const uint64_t in = pos - base;
            size_t take = (size_t)(x.len - in);
            if (take > n - done) take = n - done;
            if (iso_read_at((uint64_t)x.lba * ISO_SECTOR + in, (uint8_t*)buf + done, take)) {
                if (!done) { errno = EIO; return -1; }
                break;
            }
            done += take;
        }
        base += x.len;
    }
    return (ssize_t)done;
}

/* ---- descriptors ---- */

static iso_handle* handle_of(int fd)
{
    if (fd < ISO_FD_BASE || fd >= ISO_FD_BASE + ISO_MAX_OPEN) return NULL;
    iso_handle* h = &s_h[fd - ISO_FD_BASE];
    return h->used ? h : NULL;
}

static int handle_new(int32_t id)
{
    static int inited;
    pthread_mutex_lock(&s_tab_lock);
    if (!inited) {
        for (int i = 0; i < ISO_MAX_OPEN; i++) pthread_mutex_init(&s_h[i].lock, NULL);
        inited = 1;
    }
    for (int i = 0; i < ISO_MAX_OPEN; i++) {
        if (!s_h[i].used) {
            s_h[i].used = 1; s_h[i].node = id; s_h[i].pos = 0; s_h[i].fp = NULL;
            pthread_mutex_unlock(&s_tab_lock);
            return ISO_FD_BASE + i;
        }
    }
    pthread_mutex_unlock(&s_tab_lock);
    errno = EMFILE;
    return -1;
}

static void handle_free(iso_handle* h)
{
    pthread_mutex_lock(&s_tab_lock);
    h->used = 0; h->fp = NULL;
    pthread_mutex_unlock(&s_tab_lock);
}

static ssize_t h_read(iso_handle* h, void* buf, size_t n)
{
    pthread_mutex_lock(&h->lock);
    const ssize_t r = iso_file_read(h->node, h->pos, buf, n);
    if (r > 0) h->pos += (uint64_t)r;
    pthread_mutex_unlock(&h->lock);
    return r;
}

static int64_t h_seek(iso_handle* h, int64_t off, int whence)
{
    pthread_mutex_lock(&h->lock);
    int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (int64_t)h->pos
                 : whence == SEEK_END ? (int64_t)s_iso.node[h->node].size : -1;
    int64_t to = base < 0 ? -1 : base + off;
    if (to >= 0) h->pos = (uint64_t)to;
    pthread_mutex_unlock(&h->lock);
    if (to < 0) errno = EINVAL;
    return to;
}

/* FILE* over a handle (fopencookie: glibc, and bionic from API 24). */
static ssize_t ck_read(void* c, char* buf, size_t n) { return h_read(&s_h[(intptr_t)c], buf, n); }
static ssize_t ck_write(void* c, const char* buf, size_t n) { (void)c; (void)buf; (void)n; errno = EROFS; return -1; }
static int ck_seek(void* c, off64_t* off, int whence)
{
    const int64_t r = h_seek(&s_h[(intptr_t)c], (int64_t)*off, whence);
    if (r < 0) return -1;
    *off = (off64_t)r;
    return 0;
}
static int ck_close(void* c) { handle_free(&s_h[(intptr_t)c]); return 0; }

static FILE* file_over(int fd, const char* mode)
{
    iso_handle* h = handle_of(fd);
    if (!h) { errno = EBADF; return NULL; }
    const cookie_io_functions_t io = { ck_read, ck_write, ck_seek, ck_close };
    FILE* f = fopencookie((void*)(intptr_t)(fd - ISO_FD_BASE), mode, io);
    if (f) h->fp = f;
    return f;
}

static int wants_write(int flags) { return (flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND)); }
static int mode_writes(const char* m) { return m && (strchr(m, 'w') || strchr(m, 'a') || strchr(m, '+')); }

/* ---- the wrapped calls ---- */

int __wrap_open(const char* path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & (O_CREAT
#ifdef O_TMPFILE
                 | O_TMPFILE
#endif
                 )) {
        va_list ap; va_start(ap, flags); mode = (mode_t)va_arg(ap, int); va_end(ap);
    }
    const int32_t id = iso_lookup(path);
    if (id == -2) return __real_open(path, flags, mode);
    if (id < 0) { errno = (flags & O_CREAT) ? EROFS : ENOENT; return -1; }
    if (wants_write(flags)) { errno = EROFS; return -1; }
    if (s_iso.node[id].dir && !(flags & O_DIRECTORY)) { errno = EISDIR; return -1; }
    return handle_new(id);
}

int __wrap_stat(const char* path, struct stat* st)
{
    const int32_t id = iso_lookup(path);
    if (id == -2) return __real_stat(path, st);
    if (id < 0) { errno = ENOENT; return -1; }
    iso_fill_stat(id, st);
    return 0;
}

int __wrap_lstat(const char* path, struct stat* st)
{
    const int32_t id = iso_lookup(path);
    if (id == -2) return __real_lstat(path, st);
    if (id < 0) { errno = ENOENT; return -1; }
    iso_fill_stat(id, st);
    return 0;
}

int __wrap_fstat(int fd, struct stat* st)
{
    iso_handle* h = handle_of(fd);
    if (!h) return __real_fstat(fd, st);
    iso_fill_stat(h->node, st);
    return 0;
}

int __wrap_access(const char* path, int mode)
{
    const int32_t id = iso_lookup(path);
    if (id == -2) return __real_access(path, mode);
    if (id < 0) { errno = ENOENT; return -1; }
    if (mode & W_OK) { errno = EROFS; return -1; }
    return 0;
}

ssize_t __wrap_read(int fd, void* buf, size_t n)
{
    iso_handle* h = handle_of(fd);
    return h ? h_read(h, buf, n) : __real_read(fd, buf, n);
}

ssize_t __wrap_pread(int fd, void* buf, size_t n, off_t off)
{
    iso_handle* h = handle_of(fd);
    if (!h) return __real_pread(fd, buf, n, off);
    if (off < 0) { errno = EINVAL; return -1; }
    return iso_file_read(h->node, (uint64_t)off, buf, n);
}

off_t __wrap_lseek(int fd, off_t off, int whence)
{
    iso_handle* h = handle_of(fd);
    return h ? (off_t)h_seek(h, (int64_t)off, whence) : __real_lseek(fd, off, whence);
}

int __wrap_close(int fd)
{
    iso_handle* h = handle_of(fd);
    if (!h) return __real_close(fd);
    handle_free(h);
    return 0;
}

FILE* __wrap_fopen(const char* path, const char* mode)
{
    const int32_t id = iso_lookup(path);
    if (id == -2) return __real_fopen(path, mode);
    if (id < 0) { errno = mode_writes(mode) ? EROFS : ENOENT; return NULL; }
    if (mode_writes(mode)) { errno = EROFS; return NULL; }
    if (s_iso.node[id].dir) { errno = EISDIR; return NULL; }
    const int fd = handle_new(id);
    if (fd < 0) return NULL;
    FILE* f = file_over(fd, "r");
    if (!f) handle_free(&s_h[fd - ISO_FD_BASE]);
    return f;
}

FILE* __wrap_fdopen(int fd, const char* mode)
{
    if (!handle_of(fd)) return __real_fdopen(fd, mode);
    if (mode_writes(mode)) { errno = EROFS; return NULL; }
    return file_over(fd, "r");
}

int __wrap_fileno(FILE* f)
{
    if (f) {
        for (int i = 0; i < ISO_MAX_OPEN; i++)
            if (s_h[i].used && s_h[i].fp == f) return ISO_FD_BASE + i;
    }
    return __real_fileno(f);
}

static iso_dir* dir_of(DIR* d)
{
    iso_dir* x = (iso_dir*)d;
    if (!d) return NULL;
    for (int i = 0; i < ISO_MAX_DIRS; i++) if (s_dirs[i] == x) return x;
    return NULL;
}

DIR* __wrap_opendir(const char* path)
{
    const int32_t id = iso_lookup(path);
    if (id == -2) return __real_opendir(path);
    if (id < 0) { errno = ENOENT; return NULL; }
    if (!s_iso.node[id].dir) { errno = ENOTDIR; return NULL; }
    iso_dir* x = (iso_dir*)calloc(1, sizeof *x);
    if (!x) { errno = ENOMEM; return NULL; }
    x->magic = ISO_DIR_MAGIC; x->node = id; x->cursor = s_iso.node[id].first_child; x->dots = 2;
    pthread_mutex_lock(&s_tab_lock);
    int slot = -1;
    for (int i = 0; i < ISO_MAX_DIRS; i++) if (!s_dirs[i]) { s_dirs[i] = x; slot = i; break; }
    pthread_mutex_unlock(&s_tab_lock);
    if (slot < 0) { free(x); errno = EMFILE; return NULL; }
    return (DIR*)x;
}

struct dirent* __wrap_readdir(DIR* d)
{
    iso_dir* x = dir_of(d);
    if (!x) return __real_readdir(d);
    memset(&x->ent, 0, sizeof x->ent);
    if (x->dots) {
        const int dot2 = x->dots == 1;
        x->dots--;
        strcpy(x->ent.d_name, dot2 ? ".." : ".");
        x->ent.d_type = DT_DIR;
        x->ent.d_ino = (ino_t)x->node + 1;
        return &x->ent;
    }
    if (x->cursor < 0) return NULL;
    const iso_node* n = &s_iso.node[x->cursor];
    snprintf(x->ent.d_name, sizeof x->ent.d_name, "%s", n->name);
    x->ent.d_type = n->dir ? DT_DIR : DT_REG;
    x->ent.d_ino = (ino_t)x->cursor + 1;
    x->cursor = n->next;
    return &x->ent;
}

void __wrap_rewinddir(DIR* d)
{
    iso_dir* x = dir_of(d);
    if (!x) { __real_rewinddir(d); return; }
    x->cursor = s_iso.node[x->node].first_child;
    x->dots = 2;
}

int __wrap_closedir(DIR* d)
{
    iso_dir* x = dir_of(d);
    if (!x) return __real_closedir(d);
    pthread_mutex_lock(&s_tab_lock);
    for (int i = 0; i < ISO_MAX_DIRS; i++) if (s_dirs[i] == x) s_dirs[i] = NULL;
    pthread_mutex_unlock(&s_tab_lock);
    free(x);
    return 0;
}

/* _FORTIFY_SOURCE entry points: the checked forms of open/read/pread that
 * glibc's and bionic's headers call in place of the plain ones (bionic's
 * two-argument open() is always __open_2). They land here and continue as the
 * plain calls, so a fortified caller reaches the image too. */
int __wrap___open_2(const char* path, int flags) { return __wrap_open(path, flags); }
ssize_t __wrap___read_chk(int fd, void* buf, size_t n, size_t buf_size)
{
    if (n > buf_size) abort();
    return __wrap_read(fd, buf, n);
}
ssize_t __wrap___pread_chk(int fd, void* buf, size_t n, off_t off, size_t buf_size)
{
    if (n > buf_size) abort();
    return __wrap_pread(fd, buf, n, off);
}
