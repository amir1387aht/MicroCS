/*
 * MicroCS - virtual filesystem (optional module, MCS_ENABLE_FS).
 *
 * A VFS is a small mount table. Each mount maps a path prefix to a backend
 * (RAM, POSIX directory, LittleFS, or your own) through mcs_vfs_ops_t.
 * Paths are normalised before they reach a backend: "." and ".." are resolved,
 * and ".." can never leave the VFS root, so a backend only ever sees absolute
 * paths inside its own mount ("/", "/a/b.cs").
 */
#ifndef MCS_VFS_H
#define MCS_VFS_H
#include "mcs.h"
#ifdef __cplusplus
extern "C" {
#endif

#ifndef MCS_VFS_MAX_MOUNTS
#define MCS_VFS_MAX_MOUNTS 4
#endif
#ifndef MCS_VFS_PATH_MAX
#define MCS_VFS_PATH_MAX 128
#endif

/* error codes (negative) */
enum {
    MCS_VFS_OK = 0, MCS_VFS_ENOENT = -1, MCS_VFS_EEXIST = -2, MCS_VFS_ENOTDIR = -3,
    MCS_VFS_EISDIR = -4, MCS_VFS_ENOSPC = -5, MCS_VFS_EACCES = -6, MCS_VFS_EIO = -7,
    MCS_VFS_ENOTEMPTY = -8, MCS_VFS_EINVAL = -9, MCS_VFS_ENOMEM = -10, MCS_VFS_ENAMETOOLONG = -11,
    MCS_VFS_EBUSY = -12   /* the file is open (ESP-IDF LittleFS refuses to delete / rename it then) */
};
/* open flags */
#define MCS_VFS_READ   0x01
#define MCS_VFS_WRITE  0x02    /* create + truncate */
#define MCS_VFS_APPEND 0x04    /* create + append   */
#define MCS_VFS_UPDATE 0x08    /* write without truncating/creating */
#define MCS_VFS_CREATE 0x10    /* create if missing (with UPDATE) */
#define MCS_VFS_EXCL   0x20    /* fail if already present */
#define MCS_VFS_TRUNC  0x40    /* truncate an existing file */
#define MCS_VFS_WRITABLE (MCS_VFS_WRITE | MCS_VFS_APPEND | MCS_VFS_UPDATE)
/* mount flags */
#define MCS_VFS_RDONLY 0x01
#define MCS_VFS_NOEXEC 0x02    /* files may be read but not run as scripts */

typedef struct { uint32_t size; bool is_dir; } mcs_vfs_stat_t;
/* capacity of the filesystem behind a mount (DriveInfo, shell `df`) */
typedef struct {
    uint64_t total;          /* bytes the filesystem can hold */
    uint64_t free;           /* bytes still available to files */
    const char* format;      /* "littlefs", "yaffs2", "ramfs", ... */
    const char* mount;       /* filled by mcs_vfs_statfs: the mount prefix */
} mcs_vfs_statfs_t;
typedef int (*mcs_vfs_list_cb)(void* ud, const char* name, const mcs_vfs_stat_t* st); /* non-zero stops */

typedef struct mcs_vfs_ops {
    int (*open)(void* ctx, const char* path, int flags, void** fh);
    int (*read)(void* ctx, void* fh, void* buf, size_t n);         /* bytes read or <0 */
    int (*write)(void* ctx, void* fh, const void* buf, size_t n);  /* bytes written or <0 */
    int (*close)(void* ctx, void* fh);
    int (*stat)(void* ctx, const char* path, mcs_vfs_stat_t* st);
    int (*remove)(void* ctx, const char* path);                    /* file or empty dir */
    int (*mkdir)(void* ctx, const char* path);
    int (*rename)(void* ctx, const char* from, const char* to);    /* may be NULL */
    int (*list)(void* ctx, const char* path, mcs_vfs_list_cb cb, void* ud);
    int (*statfs)(void* ctx, mcs_vfs_statfs_t* st);                /* may be NULL */
    /* Optional stream operations. Offsets/positions are limited to INT32_MAX.
     * seek returns an error code and fills position; origin: 0 begin, 1 current, 2 end. */
    int (*seek)(void* ctx, void* fh, int32_t offset, int origin, int32_t* position);
    int (*flush)(void* ctx, void* fh);
} mcs_vfs_ops_t;

typedef struct {
    char prefix[32];
    const mcs_vfs_ops_t* ops;
    void* ctx;
    uint8_t flags;
} mcs_vfs_mount_t;

/* Optional lock around every backend call, for VFSs used from several OS threads
 * (set by the thread module, mcs_threads.h; NULL = no locking, single thread). */
typedef struct mcs_vfs_lock {
    void (*enter)(void* ud);
    void (*leave)(void* ud);
    void* ud;
} mcs_vfs_lock_t;

typedef struct mcs_vfs {
    mcs_vfs_mount_t mounts[MCS_VFS_MAX_MOUNTS];
    int count;
    /* scratch allocator for whole-file reads; NULL = realloc/free */
    mcs_realloc_fn realloc_fn;
    void* alloc_ud;
    const mcs_vfs_lock_t* lock;  /* NULL = single-threaded */
} mcs_vfs_t;

/* Snapshot dispatch: mount-table compaction must not retarget a live stream.
 * The backend context and lock must outlive all open handles. */
typedef struct {
    mcs_vfs_mount_t* m; /* legacy reference; do not dereference after mount changes */
    void* fh;
    const mcs_vfs_lock_t* lock;
    const mcs_vfs_ops_t* ops;
    void* ctx;
} mcs_vfs_file_t;

void mcs_vfs_init(mcs_vfs_t* vfs);
int mcs_vfs_mount(mcs_vfs_t* vfs, const char* prefix, const mcs_vfs_ops_t* ops, void* ctx, uint8_t flags);
int mcs_vfs_umount(mcs_vfs_t* vfs, const char* prefix);

/* Normalise `path` into `out` (absolute, no "."/".." / duplicate slashes). */
int mcs_vfs_normalize(const char* path, char* out, size_t cap);

int mcs_vfs_open(mcs_vfs_t* vfs, const char* path, int flags, mcs_vfs_file_t* f);
int mcs_vfs_read(mcs_vfs_file_t* f, void* buf, size_t n);
int mcs_vfs_write(mcs_vfs_file_t* f, const void* buf, size_t n);
int mcs_vfs_close(mcs_vfs_file_t* f);
int mcs_vfs_seek(mcs_vfs_file_t* f, int32_t offset, int origin, int32_t* position);
int mcs_vfs_flush(mcs_vfs_file_t* f);
int mcs_vfs_stat(mcs_vfs_t* vfs, const char* path, mcs_vfs_stat_t* st);
int mcs_vfs_remove(mcs_vfs_t* vfs, const char* path);
int mcs_vfs_mkdir(mcs_vfs_t* vfs, const char* path);
int mcs_vfs_rename(mcs_vfs_t* vfs, const char* from, const char* to);
int mcs_vfs_list(mcs_vfs_t* vfs, const char* path, mcs_vfs_list_cb cb, void* ud);
/* Size and free space of the filesystem that holds `path`. MCS_VFS_EINVAL if
 * the backend cannot tell (no statfs op). */
int mcs_vfs_statfs(mcs_vfs_t* vfs, const char* path, mcs_vfs_statfs_t* st);
/* MCS_VFS_ENOSPC when `len` bytes will not fit at `path` (free space, plus the
 * current size of the file it replaces unless appending); OK when they fit or the
 * filesystem cannot tell. Used by mcs_vfs_write_file and the shell's `put`. */
int mcs_vfs_check_space(mcs_vfs_t* vfs, const char* path, uint64_t len, bool append);
/* mount flags that apply to `path` (0 if unmounted) */
int mcs_vfs_flags(mcs_vfs_t* vfs, const char* path);

/* Whole-file helpers. The buffer from read_file is NUL-terminated and must be
 * released with mcs_vfs_free. */
int mcs_vfs_read_file(mcs_vfs_t* vfs, const char* path, char** data, size_t* len);
int mcs_vfs_write_file(mcs_vfs_t* vfs, const char* path, const void* data, size_t len, bool append);
void mcs_vfs_free(mcs_vfs_t* vfs, void* data, size_t len);
const char* mcs_vfs_strerror(int err);

/* Run a script (source or .mcsb image) from the VFS. Honours MCS_VFS_NOEXEC. */
mcs_result_t mcs_exec_file(mcs_vm_t* vm, mcs_vfs_t* vfs, const char* path);
#if MCS_ENABLE_COMPILER
/* Compile a source file without running it. */
mcs_result_t mcs_check_file(mcs_vm_t* vm, mcs_vfs_t* vfs, const char* path);
#endif

/* C# System.IO subset: File, Directory, Path, DriveInfo. Stores `vfs` in MCS_EXT_VFS. */
void mcs_fs_open_lib(mcs_vm_t* vm, mcs_vfs_t* vfs);

/* ---- LittleFS backend (optional, needs littlefs; see modules/fs/mcs_vfs_lfs.c) ----
 * ctx = a mounted `lfs_t*`. Enable with -DMCS_ENABLE_LFS=1. */
#ifndef MCS_ENABLE_LFS
#define MCS_ENABLE_LFS 0
#endif
#ifndef MCS_ENABLE_TINYFS
#define MCS_ENABLE_TINYFS 0
#endif
#if MCS_ENABLE_LFS
extern const mcs_vfs_ops_t mcs_lfs_ops;
#if MCS_ENABLE_FLASH
#include "mcs_flash.h"
struct lfs_config;
/* Fill `cfg` (zeroed first) for LittleFS on a NOR or NAND partition: block
 * device callbacks, geometry, cache/lookahead sizes. On NAND, factory/worn bad
 * blocks report LFS_ERR_CORRUPT so LittleFS relocates around them, and blocks
 * that fail to erase/program are marked bad. The partition's first two blocks
 * hold the superblock and must be good (MCS_VFS_EIO otherwise - start the
 * partition elsewhere, or use YAFFS2). Buffers are left to lfs_malloc;
 * set cfg->read_buffer etc. afterwards for LFS_NO_MALLOC builds. */
int mcs_lfs_flash_config(struct lfs_config* cfg, mcs_flash_part_t* part);
#endif
#endif

/* ---- YAFFS2 backend (optional, needs yaffs2 "direct"; see modules/fs/mcs_vfs_yaffs.c) ----
 * ctx = a `struct yaffs_dev*` that is added and mounted (yaffs_mount(name)).
 * Enable with -DMCS_ENABLE_YAFFS=1. YAFFS2 is GPLv2 (or commercial licence
 * from Aleph One) - linking it makes the firmware a derived work. */
#ifndef MCS_ENABLE_YAFFS
#define MCS_ENABLE_YAFFS 0
#endif
#if MCS_ENABLE_YAFFS
extern const mcs_vfs_ops_t mcs_yaffs_ops;
#if MCS_ENABLE_FLASH
#include "mcs_flash.h"
struct yaffs_dev;
/* Zero `dev`, set YAFFS2 geometry + driver callbacks for the partition and
 * yaffs_add_device() it under `name` (e.g. "/nand", must stay valid).
 * NOR: 512/2048-byte chunks with in-band tags. NAND: page-sized chunks,
 * in-band tags (MCS_YAFFS_NAND_INBAND=1, default: all metadata under the
 * chip's data ECC) or packed tags in the spare area at MCS_YAFFS_OOB_OFFSET. */
int mcs_yaffs_flash_dev(struct yaffs_dev* dev, mcs_flash_part_t* part, const char* name);
#endif
#endif

/* ---- TinyFS: built-in flash filesystem (optional, MCS_ENABLE_TINYFS) -------
 * A small log-structured filesystem for NOR-type flash with no extra sources:
 * the MCU's own flash (STM32 with no external chip, a few KB of a 128 KB part),
 * SPI NOR, or any region described by mcs_intflash_init() (mcs_flash.h).
 * Power-fail safe (CRC'd records, garbage collection with a commit record),
 * wear-levelled by rotating through the erase blocks, a RAM index of
 * MCS_TINYFS_MAX_FILES entries. Needs >= 2 erase blocks (more = better use
 * of the space: with n blocks about (n-1)/n of the region holds data).
 * Limits: files are written sequentially (create/truncate, then append),
 * rename moves files and empty directories, paths up to 127 bytes.
 * ctx = mcs_tinyfs_t* (mcs_tinyfs_mount, or mcs_flashfs_mount with MCS_FLASHFS_TINYFS). */
#if MCS_ENABLE_TINYFS && MCS_ENABLE_FLASH
#include "mcs_flash.h"
#ifndef MCS_FLASHFS_FORMAT_IF_NEEDED
#define MCS_FLASHFS_FORMAT_IF_NEEDED 1   /* blank or foreign partition: format it          */
#define MCS_FLASHFS_FORMAT           2   /* erase + format unconditionally (factory reset) */
#endif
#define MCS_TINYFS_MAX_BLOCKS 32
typedef struct {
    uint32_t id;               /* 0 = free slot                        */
    uint32_t name_addr;        /* region offset of the live NAME record */
    uint32_t size;             /* bytes in flash                       */
    uint32_t rec;              /* flash bytes held by live records     */
    uint32_t hash;
    uint8_t nlen, dir;
} mcs_tinyfs_entry_t;
typedef struct {
    uint32_t id, pos;
    uint16_t len;              /* bytes waiting in buf                 */
    int16_t err;
    uint8_t flags, used;
    uint8_t buf[MCS_TINYFS_CHUNK];
} mcs_tinyfs_handle_t;
typedef struct mcs_tinyfs {
    mcs_flash_part_t part;
    mcs_flash_t* f;
    uint32_t base, bsize, nblk, unit, hs, cs, maxrec;
    uint32_t seq[MCS_TINYFS_MAX_BLOCKS], end[MCS_TINYFS_MAX_BLOCKS];
    uint8_t valid[MCS_TINYFS_MAX_BLOCKS], sealed[MCS_TINYFS_MAX_BLOCKS];
    int head;
    uint32_t off, next_id, max_seq, live, allowed;
    uint8_t mounted;
    mcs_tinyfs_entry_t ent[MCS_TINYFS_MAX_FILES];
    mcs_tinyfs_handle_t h[MCS_TINYFS_HANDLES];
} mcs_tinyfs_t;
extern const mcs_vfs_ops_t mcs_tinyfs_ops;
/* Mount the blocks `part` selects. flags: MCS_FLASHFS_FORMAT_IF_NEEDED (format a blank or
 * foreign region) or MCS_FLASHFS_FORMAT (erase it first). Returns MCS_VFS_OK or MCS_VFS_E*. */
int mcs_tinyfs_mount(mcs_tinyfs_t* fs, const mcs_flash_part_t* part, int flags);
int mcs_tinyfs_unmount(mcs_tinyfs_t* fs);   /* flushes open files */
#endif

/* ---- one call: LittleFS, YAFFS2 or TinyFS on any mcs_flash_t (modules/fs/mcs_flashfs.c) ----
 * Every port has an internal-flash driver (mcs_rp2_flash_init, mcs_stm32_flash_init,
 * mcs_esp32_partition_flash, mcs_zephyr_flash_area_init) and the SPI NOR/NAND
 * drivers work on any board, so a firmware gets persistent files with:
 *
 *   static mcs_flashfs_t fs;
 *   if (mcs_flashfs_mount(&fs, &my_flash, 0, 0, MCS_FLASHFS_DEFAULT, MCS_FLASHFS_FORMAT_IF_NEEDED) == 0) {
 *       cfg.fs_ops = fs.ops; cfg.fs_ctx = fs.ctx;          // mcs_runtime, or mcs_vfs_mount(...)
 *   }
 *
 * The lfs_t / yaffs_dev / mcs_tinyfs_t live in a small static table (MCS_FLASHFS_MAX). */
#if MCS_ENABLE_FLASH && (MCS_ENABLE_LFS || MCS_ENABLE_YAFFS || MCS_ENABLE_TINYFS)
#define MCS_HAVE_FLASHFS 1               /* a flash filesystem is compiled in (for #if in firmware) */
#include "mcs_flash.h"
#define MCS_FLASHFS_LITTLEFS 1
#define MCS_FLASHFS_YAFFS2   2
#define MCS_FLASHFS_TINYFS   3
#if MCS_ENABLE_LFS
#define MCS_FLASHFS_DEFAULT MCS_FLASHFS_LITTLEFS
#elif MCS_ENABLE_YAFFS
#define MCS_FLASHFS_DEFAULT MCS_FLASHFS_YAFFS2
#else
#define MCS_FLASHFS_DEFAULT MCS_FLASHFS_TINYFS
#endif
#ifndef MCS_FLASHFS_FORMAT_IF_NEEDED
#define MCS_FLASHFS_FORMAT_IF_NEEDED 1
#define MCS_FLASHFS_FORMAT           2
#endif
typedef struct {
    const mcs_vfs_ops_t* ops;            /* hand these to mcs_vfs_mount / mcs_runtime_cfg_t */
    void* ctx;
    int kind;                            /* MCS_FLASHFS_LITTLEFS / _YAFFS2 / _TINYFS */
    int slot;
    mcs_flash_part_t part;
    char name[12];                       /* YAFFS2 device name */
} mcs_flashfs_t;
/* first_block/block_count select erase blocks of `flash` (0, 0 = all of it).
 * Returns MCS_VFS_OK or a negative MCS_VFS_E* code. */
int mcs_flashfs_mount(mcs_flashfs_t* fs, mcs_flash_t* flash, uint32_t first_block, uint32_t block_count,
                      int kind, int flags);
int mcs_flashfs_unmount(mcs_flashfs_t* fs);
const char* mcs_flashfs_kind_name(int kind);    /* "littlefs" / "yaffs2" / "tinyfs" */
#endif

/* ---- built-in backends ---- */
/* RAM filesystem. `limit` caps total file bytes (0 = unlimited: statfs then
 * reports 2 GB). The allocator may be mcs_pool_realloc over a static buffer. */
typedef struct mcs_ramfs {
    struct mcs_ramfs_node* nodes;
    size_t used, limit;
    mcs_realloc_fn realloc_fn;
    void* alloc_ud;
} mcs_ramfs_t;
extern const mcs_vfs_ops_t mcs_ramfs_ops;
void mcs_ramfs_init(mcs_ramfs_t* fs, size_t limit, mcs_realloc_fn realloc_fn, void* alloc_ud);
void mcs_ramfs_free(mcs_ramfs_t* fs);

/* POSIX directory (Linux, macOS, MinGW, ESP-IDF VFS). ctx = mcs_posixfs_t with the host root. */
typedef struct { char root[256]; } mcs_posixfs_t;
extern const mcs_vfs_ops_t mcs_posixfs_ops;
int mcs_posixfs_init(mcs_posixfs_t* fs, const char* host_dir);

#ifdef __cplusplus
}
#endif
#endif
