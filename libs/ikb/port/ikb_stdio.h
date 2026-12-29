#ifndef IKB_STDIO_H
#define IKB_STDIO_H

#include <stdio.h>

#include "ikb/ikb_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Standard malloc/free ikb_alloc_t helper
 * ------------------------------------------------------------------------- */
ikb_alloc_t        ikb_stdio_alloc(void);
const ikb_alloc_t *ikb_stdio_alloc_ptr(void);

/* -------------------------------------------------------------------------
 * Stateless FILE* / POSIX fd ikb_io_t adapter (pread/pwrite + fstat + fsync)
 * ------------------------------------------------------------------------- */
typedef struct {
    FILE *fp;
    int   fd;
    bool  writable;
    bool  owns_fp;
} ikb_stdio_file_t;

ikb_err_t ikb_stdio_wrap_file(ikb_stdio_file_t *st, FILE *fp, bool writable, ikb_io_t *out_io);
ikb_err_t ikb_stdio_open_read(ikb_stdio_file_t *st, const char *path, ikb_io_t *out_io);
ikb_err_t ikb_stdio_open_rw(ikb_stdio_file_t *st, const char *path, bool truncate, ikb_io_t *out_io);
void      ikb_stdio_close(ikb_stdio_file_t *st);

/* -------------------------------------------------------------------------
 * Fixed and growable in-memory ikb_io_t adapters
 * ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *ro_data;
    uint8_t       *rw_data;
    size_t         size;
    size_t         cap;
} ikb_mem_io_t;

void ikb_mem_io_init_ro(ikb_mem_io_t *m, const void *data, size_t size, ikb_io_t *out_io);
void ikb_mem_io_init_rw(ikb_mem_io_t *m, void *data, size_t size, size_t cap, ikb_io_t *out_io);

typedef struct {
    uint8_t *data;
    size_t   size;
    size_t   cap;
    bool     write_only;
} ikb_grow_io_t;

void ikb_grow_io_init(ikb_grow_io_t *g, bool write_only, ikb_io_t *out_io);
void ikb_grow_io_free(ikb_grow_io_t *g);

/* -------------------------------------------------------------------------
 * POSIX atomic file publish helper (design.md §6.3):
 *   write <path>.tmp -> fflush + fsync(file) -> rename(tmp, path) -> fsync(dir)
 * ------------------------------------------------------------------------- */
typedef struct {
    ikb_stdio_file_t file;
    char            *target_path;
    char            *tmp_path;
    bool             active;
} ikb_atomic_file_t;

ikb_err_t ikb_atomic_begin(ikb_atomic_file_t *af, const char *target_path, ikb_io_t *out_io);
ikb_err_t ikb_atomic_commit(ikb_atomic_file_t *af);
void      ikb_atomic_abort(ikb_atomic_file_t *af);

ikb_err_t ikb_atomic_write_buf(const char *target_path, const void *data, size_t size);

/* -------------------------------------------------------------------------
 * InkBook-scoped directory startup recovery scanner (design.md §6.3):
 *   ONLY inspects *.ikb.{bak,tmp} and *.ikc.{bak,tmp}.
 *   Non-InkBook .bak / .tmp files (e.g. progress.wrp.bak) are NEVER touched!
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32_t bak_rolled_back;
    uint32_t bak_cleaned;
    uint32_t tmp_published;
    uint32_t tmp_removed;
} ikb_recover_stats_t;

ikb_err_t ikb_recover_dir(const char *dir_path, ikb_recover_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* IKB_STDIO_H */
