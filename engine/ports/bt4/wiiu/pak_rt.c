/* WiiU-PORT-LAB: the game's archives as a few pack files on the SD card instead of ~116,000 loose files. GPL-3.0.
 * Built WITHOUT the wpl-le pass (native, devkitPPC's GCC), like io_rt.c.
 *
 * The data installed from the user's disc has the four AFS archives as folders of numbered files
 * (gamedata/pzs4us0/00042.bin is archive 0, file 42): 116,677 files, which take hours to copy to a FAT32 card one by
 * one. wiiu/make-pak.py packs each folder into pzs4usN.pak (and pzs4usN.pak.1, .2 ... past PAK_VOLUME bytes) next
 * to it. Here the system's "fs" device (newlib's devoptab, WUT's) is wrapped: opening or asking the size of
 * <BT3_DATA>/pzs4usN/NNNNN.bin, when that archive has a pack, is answered from the pack; every other path (mods/,
 * the disc folder, saves, logs, the title's content) goes to the device as before. The game and the port's code are
 * not changed: whatever builds those names (plat_file.c, the ADX streams, the profiles) keeps working. With no pack,
 * nothing is wrapped for that archive and the loose files are read as before.
 *
 * Pack format (big-endian): "WPLPAK1\0", u32 files, u32 volumes, then per file {u32 volume, u32 offset, u32 size}
 * (size 0xFFFFFFFF: no such file), then the data, each file at a 64-byte boundary of its volume. Volume 0 is the
 * .pak itself (the table at its start), volume k the file .pak.k. A volume stays under 2 GB (off_t is 32-bit here).
 */
#include <coreinit/debug.h>
#include <coreinit/mutex.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/stat.h>

#define PARTS 4
#define VOLS 8

typedef struct Part {
    uint32_t count, vols;
    uint32_t *table; /* volume, offset, size per file */
    char path[VOLS][160];
} Part;

/* a file the game opened that is served from a pack */
typedef struct PakFile {
    void *dev;   /* the device's own file, open on the volume */
    uint32_t off, size, pos;
    int part, vol;
} PakFile;

/* Volumes kept open (BT4_PAK_KEEP, on unless =0): a closed file's device file waits here for the next file of the
   same volume instead of being closed. Opening a pack volume on the SD card costs milliseconds, and the game opens
   a voice line or a streamed effect three or four times on its own thread when it starts it (snd_adx.c: the file,
   its header for its length, the format check): in the heavy demo those were among the 70-250 ms frames (task 6.5).
   The same bytes are read: every read seeks first (pak_read). */
#define KEEP 8
static struct { void *dev; int part, vol; } sKeep[KEEP];
static int sKeepOn = -1;
static unsigned sKeepHits, sKeepOpens;

static devoptab_t sDev;          /* the wrapper, under the name "fs" */
static const devoptab_t *sOrig;  /* the device it wraps */
static Part sPart[PARTS];
static char sRoot[160];
static size_t sRootLen;
static OSMutex sLock;
static struct { void *fs; PakFile *f; } sOpen[256];
static char sNote[PARTS][200]; /* what became of each archive's pack (pakrt_report: the log is not open yet) */

/* the archive and file of <root>/pzs4usN/NNNNN.bin, if path is that and the archive has a pack */
static int match(const char *path, int *part, uint32_t *file)
{
    const char *p;
    uint32_t n = 0;
    int i;
    if (sRootLen == 0 || strncmp(path, sRoot, sRootLen) != 0 || path[sRootLen] != '/') {
        return 0;
    }
    p = path + sRootLen + 1;
    if (strncmp(p, "pzs4us", 6) != 0 || p[6] < '0' || p[6] >= '0' + PARTS || p[7] != '/') {
        return 0;
    }
    *part = p[6] - '0';
    p += 8;
    for (i = 0; p[i] >= '0' && p[i] <= '9'; i++) {
        n = n * 10 + (uint32_t)(p[i] - '0');
    }
    if (i == 0 || strcmp(p + i, ".bin") != 0 || sPart[*part].table == NULL) {
        return 0;
    }
    *file = n;
    return 1;
}

static const uint32_t *entry(int part, uint32_t file)
{
    const uint32_t *e;
    if (file >= sPart[part].count) {
        return NULL;
    }
    e = &sPart[part].table[file * 3];
    return e[2] == 0xFFFFFFFFu || e[0] >= sPart[part].vols ? NULL : e;
}

static PakFile *mine(void *fs, int forget)
{
    PakFile *f = NULL;
    int i;
    OSLockMutex(&sLock);
    for (i = 0; i < 256; i++) {
        if (sOpen[i].fs == fs && fs != NULL) {
            f = sOpen[i].f;
            if (forget) {
                sOpen[i].fs = NULL;
                sOpen[i].f = NULL;
            }
            break;
        }
    }
    OSUnlockMutex(&sLock);
    return f;
}

static void fill_stat(struct stat *st, uint32_t size)
{
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | 0444;
    st->st_size = size;
    st->st_nlink = 1;
    st->st_blksize = 2048;
    st->st_blocks = (size + 511) / 512;
}

/* The port's own logs (<root>/log.txt and err.txt): every write to them also goes to the console's system log
   (OSReport), which Aroma's "logging via TCP" sends to a PC (wiiu-remote-mcp): the log is read while the game
   runs, without taking the SD card out. BT4_LOG_CONSOLE=0: not. */
static void *volatile sLogFd[4];
static int sDatNoted;
static int is_log(const char *path)
{
    size_t n = strlen(path);
    return (n >= 8 && !strcmp(path + n - 8, "/log.txt")) || (n >= 8 && !strcmp(path + n - 8, "/err.txt")) ||
           (n >= 9 && !strcmp(path + n - 9, "/prof.txt")); /* (BT4_PROF's counts: read on the PC with the log) */
}

static int pak_open(struct _reent *r, void *fileStruct, const char *path, int flags, int mode)
{
    int part, i;
    uint32_t file;
    const uint32_t *e;
    PakFile *f;
    if (!match(path, &part, &file)) {
        int ret;
        size_t n = strlen(path);
        /* The table list (plat_mem.c reads <root>/bt4_wiiu.dat): the package's own copy when it has one. It belongs
           to one build (offsets into that build's data); a copy left on the SD card by an earlier build put the
           disc's data at the wrong places (console runs: gHeapStart[1] = 5, the heap walk that never ended). */
        if (n >= 13 && !strcmp(path + n - 13, "/bt4_wiiu.dat") && strncmp(path, "fs:/vol/content/", 16) != 0 &&
            (flags & O_ACCMODE) == O_RDONLY) {
            ret = sOrig->open_r(r, fileStruct, "fs:/vol/content/bt4_wiiu.dat", flags, mode);
            if (ret != -1) {
                if (!sDatNoted) {
                    sDatNoted = 1;
                    OSReport("pak_rt: the table list from the package (fs:/vol/content/bt4_wiiu.dat), not %s\n", path);
                }
                return ret;
            }
        }
        ret = sOrig->open_r(r, fileStruct, path, flags, mode);
        if (ret != -1 && is_log(path) && (getenv("BT4_LOG_CONSOLE") == NULL || atoi(getenv("BT4_LOG_CONSOLE")) != 0)) {
            for (i = 0; i < 4; i++) {
                if (__sync_bool_compare_and_swap(&sLogFd[i], NULL, fileStruct)) { /* (write_r gets fileStruct) */
                    break;
                }
            }
        }
        return ret;
    }
    if ((flags & O_ACCMODE) != O_RDONLY) {
        r->_errno = EROFS;
        return -1;
    }
    if ((e = entry(part, file)) == NULL) {
        r->_errno = ENOENT;
        return -1;
    }
    f = calloc(1, sizeof(*f));
    if (f == NULL || (f->dev = calloc(1, sOrig->structSize)) == NULL) {
        free(f);
        r->_errno = ENOMEM;
        return -1;
    }
    f->part = part;
    f->vol = (int)e[0];
    if (sKeepOn < 0) {
        sKeepOn = getenv("BT4_PAK_KEEP") == NULL || atoi(getenv("BT4_PAK_KEEP")) != 0;
    }
    {
        void *kept = NULL;
        OSLockMutex(&sLock);
        for (i = 0; sKeepOn && i < KEEP; i++) {
            if (sKeep[i].dev != NULL && sKeep[i].part == part && sKeep[i].vol == f->vol) {
                kept = sKeep[i].dev;
                sKeep[i].dev = NULL;
                sKeepHits++;
                break;
            }
        }
        if (kept == NULL) {
            sKeepOpens++;
        }
        OSUnlockMutex(&sLock);
        if (kept != NULL) {
            free(f->dev);
            f->dev = kept;
        } else if (sOrig->open_r(r, f->dev, sPart[part].path[e[0]], O_RDONLY, 0) == -1) {
            free(f->dev);
            free(f);
            return -1;
        }
    }
    f->off = e[1];
    f->size = e[2];
    OSLockMutex(&sLock);
    for (i = 0; i < 256 && sOpen[i].fs != NULL; i++) {
    }
    if (i < 256) {
        sOpen[i].fs = fileStruct;
        sOpen[i].f = f;
    }
    OSUnlockMutex(&sLock);
    if (i == 256) {
        sOrig->close_r(r, f->dev);
        free(f->dev);
        free(f);
        r->_errno = EMFILE;
        return -1;
    }
    return (int)(uintptr_t)fileStruct;
}

static int pak_close(struct _reent *r, void *fd)
{
    PakFile *f = mine(fd, 1);
    int ret, i;
    if (f == NULL) {
        for (i = 0; i < 4; i++) {
            __sync_bool_compare_and_swap(&sLogFd[i], fd, NULL);
        }
        return sOrig->close_r(r, fd);
    }
    if (sKeepOn > 0) {
        OSLockMutex(&sLock);
        for (i = 0; i < KEEP && sKeep[i].dev != NULL; i++) {
        }
        if (i < KEEP) {
            sKeep[i].dev = f->dev;
            sKeep[i].part = f->part;
            sKeep[i].vol = f->vol;
            if (((sKeepHits + sKeepOpens) & 1023) == 0) {
                OSReport("pak_rt: %u opens of pack files: %u from the kept ones, %u opened\n", sKeepHits + sKeepOpens,
                         sKeepHits, sKeepOpens);
            }
        }
        OSUnlockMutex(&sLock);
        if (i < KEEP) {
            free(f);
            return 0;
        }
    }
    ret = sOrig->close_r(r, f->dev);
    free(f->dev);
    free(f);
    return ret;
}

static ssize_t pak_read(struct _reent *r, void *fd, char *ptr, size_t len)
{
    PakFile *f = mine(fd, 0);
    size_t done = 0;
    if (f == NULL) {
        return sOrig->read_r(r, fd, ptr, len);
    }
    if (f->pos >= f->size) {
        return 0;
    }
    if (len > f->size - f->pos) {
        len = f->size - f->pos;
    }
    if (sOrig->seek_r(r, f->dev, (off_t)(f->off + f->pos), SEEK_SET) < 0) {
        return -1;
    }
    while (done < len) {
        ssize_t n = sOrig->read_r(r, f->dev, ptr + done, len - done);
        if (n <= 0) {
            break;
        }
        done += (size_t)n;
    }
    f->pos += (uint32_t)done;
    return (ssize_t)done;
}

static ssize_t pak_write(struct _reent *r, void *fd, const char *ptr, size_t len)
{
    if (mine(fd, 0) != NULL) {
        r->_errno = EBADF;
        return -1;
    }
    if (len > 0 && (sLogFd[0] == fd || sLogFd[1] == fd || sLogFd[2] == fd || sLogFd[3] == fd)) {
        OSReport("%.*s", (int)len, ptr); /* (OSReport reaches Aroma's log; OSConsoleWrite did not) */
    }
    return sOrig->write_r(r, fd, ptr, len);
}

static off_t pak_seek(struct _reent *r, void *fd, off_t pos, int dir)
{
    PakFile *f = mine(fd, 0);
    long long to;
    if (f == NULL) {
        return sOrig->seek_r(r, fd, pos, dir);
    }
    to = dir == SEEK_SET ? (long long)pos : dir == SEEK_CUR ? (long long)f->pos + pos : (long long)f->size + pos;
    if (to < 0 || to > 0x7FFFFFFF) {
        r->_errno = EINVAL;
        return -1;
    }
    f->pos = (uint32_t)to;
    return (off_t)to;
}

static int pak_fstat(struct _reent *r, void *fd, struct stat *st)
{
    PakFile *f = mine(fd, 0);
    if (f == NULL) {
        return sOrig->fstat_r(r, fd, st);
    }
    fill_stat(st, f->size);
    return 0;
}

static int pak_stat(struct _reent *r, const char *file, struct stat *st)
{
    int part;
    uint32_t n;
    const uint32_t *e;
    if (!match(file, &part, &n)) {
        return sOrig->stat_r(r, file, st);
    }
    if ((e = entry(part, n)) == NULL) {
        r->_errno = ENOENT;
        return -1;
    }
    fill_stat(st, e[2]);
    return 0;
}

static int pak_lstat(struct _reent *r, const char *file, struct stat *st)
{
    int part;
    uint32_t n;
    if (match(file, &part, &n) || sOrig->lstat_r == NULL) {
        return pak_stat(r, file, st);
    }
    return sOrig->lstat_r(r, file, st);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* the pack of archive `part`, if there is one: its table, read once */
static int load(int part)
{
    Part *P = &sPart[part];
    uint8_t head[16], *raw = NULL;
    FILE *fp;
    uint32_t k, i;
    snprintf(P->path[0], sizeof P->path[0], "%s/pzs4us%d.pak", sRoot, part);
    if ((fp = fopen(P->path[0], "rb")) == NULL) {
        snprintf(sNote[part], sizeof sNote[part], "pak_rt: no %s (errno %d): archive %d from its folder", P->path[0], errno, part);
        return 0;
    }
    if (fread(head, 1, 16, fp) != 16 || memcmp(head, "WPLPAK1", 8) != 0 || be32(head + 8) == 0 ||
        be32(head + 8) > 1000000 || be32(head + 12) == 0 || be32(head + 12) > VOLS ||
        (raw = malloc((size_t)be32(head + 8) * 12)) == NULL ||
        fread(raw, 12, be32(head + 8), fp) != be32(head + 8)) {
        snprintf(sNote[part], sizeof sNote[part], "pak_rt: %s is not a pack of this build: archive %d from its folder", P->path[0], part);
        free(raw);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    P->count = be32(head + 8);
    P->vols = be32(head + 12);
    for (k = 1; k < P->vols; k++) {
        snprintf(P->path[k], sizeof P->path[k], "%s/pzs4us%d.pak.%u", sRoot, part, (unsigned)k);
        if ((fp = fopen(P->path[k], "rb")) == NULL) {
            snprintf(sNote[part], sizeof sNote[part], "pak_rt: %s is missing: archive %d from its folder", P->path[k], part);
            free(raw);
            return 0;
        }
        fclose(fp);
    }
    for (i = 0; i < P->count * 3; i++) { /* (in place: the table as numbers) */
        ((uint32_t *)raw)[i] = be32(raw + i * 4);
    }
    P->table = (uint32_t *)raw;
    snprintf(sNote[part], sizeof sNote[part], "pak_rt: archive %d from %s (%u files, %u volume%s)", part, P->path[0],
             (unsigned)P->count, (unsigned)P->vols, P->vols == 1 ? "" : "s");
    return 1;
}

/* After BT3_DATA is set: the packs found in it are used. Returns how many archives come from packs. */
int pakrt_install(const char *dataRoot)
{
    int part, n = 0;
    if (sOrig != NULL || dataRoot == NULL || strlen(dataRoot) >= sizeof sRoot - 16 ||
        (sOrig = GetDeviceOpTab("fs")) == NULL || strcmp(sOrig->name, "fs") != 0) {
        sOrig = NULL;
        return 0;
    }
    snprintf(sRoot, sizeof sRoot, "%s", dataRoot);
    while (strlen(sRoot) > 0 && sRoot[strlen(sRoot) - 1] == '/') {
        sRoot[strlen(sRoot) - 1] = '\0';
    }
    for (part = 0; part < PARTS; part++) {
        n += load(part);
    }
    /* (installed without packs too: the table list from the package and the log's copy to the system log are
       this wrapper's as well; match() finds no archive then) */
    OSInitMutex(&sLock);
    sRootLen = strlen(sRoot);
    sDev = *sOrig; /* everything else as the device does it; the same file state size (files opened before stay its) */
    sDev.open_r = pak_open;
    sDev.close_r = pak_close;
    sDev.read_r = pak_read;
    sDev.write_r = pak_write;
    sDev.seek_r = pak_seek;
    sDev.fstat_r = pak_fstat;
    sDev.stat_r = pak_stat;
    sDev.lstat_r = pak_lstat;
    if (AddDevice(&sDev) < 0) { /* (replaces the device of the same name) */
        sRootLen = 0;
        sOrig = NULL;
        return 0;
    }
    return n;
}

/* what pakrt_install found, into the log */
void pakrt_report(void)
{
    int part;
    for (part = 0; part < PARTS; part++) {
        if (sNote[part][0] != '\0') {
            printf("%s\n", sNote[part]);
        }
    }
}
