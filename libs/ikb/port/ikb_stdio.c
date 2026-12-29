#include "ikb_stdio.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ikb/ikb_book.h"
#include "ikb/ikb_chapter.h"

/* -------------------------------------------------------------------------
 * Standard malloc/free allocator
 * ------------------------------------------------------------------------- */
static void *stdio_alloc_fn(void *ctx, size_t size) {
    (void)ctx;
    return malloc(size == 0u ? 1u : size);
}

static void stdio_free_fn(void *ctx, void *ptr) {
    (void)ctx;
    free(ptr);
}

static const ikb_alloc_t k_stdio_alloc = {
    stdio_alloc_fn,
    stdio_free_fn,
    NULL
};

ikb_alloc_t ikb_stdio_alloc(void) {
    return k_stdio_alloc;
}

const ikb_alloc_t *ikb_stdio_alloc_ptr(void) {
    return &k_stdio_alloc;
}

/* -------------------------------------------------------------------------
 * FILE* / POSIX fd ikb_io_t adapter
 * ------------------------------------------------------------------------- */
static ikb_err_t stdio_read_at(void *ctx, uint64_t offset, void *buf, size_t n) {
    if (ctx == NULL || (n > 0u && buf == NULL)) {
        return IKB_ERR_INVALID_ARG;
    }
    if (n == 0u) {
        return IKB_OK;
    }
    ikb_stdio_file_t *st = (ikb_stdio_file_t *)ctx;
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0u;

    if (st->fd >= 0) {
        while (done < n) {
            uint64_t pos = offset + (uint64_t)done;
            if (pos > (uint64_t) INT64_MAX) {
                return IKB_ERR_FORMAT;
            }
            ssize_t r = pread(st->fd, p + done, n - done, (off_t)pos);
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return IKB_ERR_IO;
            }
            if (r == 0) {
                /* design.md §7.1: EOF before reading n bytes returns IKB_ERR_FORMAT */
                return IKB_ERR_FORMAT;
            }
            done += (size_t)r;
        }
        return IKB_OK;
    }

    if (st->fp == NULL) {
        return IKB_ERR_IO;
    }
    if (fseeko(st->fp, (off_t)offset, SEEK_SET) != 0) {
        return IKB_ERR_FORMAT;
    }
    size_t got = fread(p, 1u, n, st->fp);
    if (got < n) {
        return feof(st->fp) ? IKB_ERR_FORMAT : IKB_ERR_IO;
    }
    return IKB_OK;
}

static ikb_err_t stdio_write_at(void *ctx, uint64_t offset, const void *buf, size_t n) {
    if (ctx == NULL || (n > 0u && buf == NULL)) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_stdio_file_t *st = (ikb_stdio_file_t *)ctx;
    if (!st->writable) {
        return IKB_ERR_IO;
    }
    if (n == 0u) {
        return IKB_OK;
    }

    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0u;
    if (st->fd >= 0) {
        while (done < n) {
            uint64_t pos = offset + (uint64_t)done;
            if (pos > (uint64_t)INT64_MAX) {
                return IKB_ERR_IO;
            }
            ssize_t w = pwrite(st->fd, p + done, n - done, (off_t)pos);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return IKB_ERR_IO;
            }
            done += (size_t)w;
        }
        return IKB_OK;
    }

    if (st->fp == NULL) {
        return IKB_ERR_IO;
    }
    if (fseeko(st->fp, (off_t)offset, SEEK_SET) != 0) {
        return IKB_ERR_IO;
    }
    if (fwrite(p, 1u, n, st->fp) != n) {
        return IKB_ERR_IO;
    }
    return IKB_OK;
}

static ikb_err_t stdio_get_size(void *ctx, uint64_t *out_size) {
    if (ctx == NULL || out_size == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_stdio_file_t *st = (ikb_stdio_file_t *)ctx;
    if (st->fp != NULL) {
        (void)fflush(st->fp);
    }
    if (st->fd >= 0) {
        struct stat sb;
        if (fstat(st->fd, &sb) != 0 || sb.st_size < 0) {
            return IKB_ERR_IO;
        }
        *out_size = (uint64_t)sb.st_size;
        return IKB_OK;
    }
    if (st->fp == NULL || fseeko(st->fp, 0, SEEK_END) != 0) {
        return IKB_ERR_IO;
    }
    off_t sz = ftello(st->fp);
    if (sz < 0) {
        return IKB_ERR_IO;
    }
    *out_size = (uint64_t)sz;
    return IKB_OK;
}

static ikb_err_t stdio_sync(void *ctx) {
    if (ctx == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_stdio_file_t *st = (ikb_stdio_file_t *)ctx;
    if (st->fp != NULL && fflush(st->fp) != 0) {
        return IKB_ERR_IO;
    }
    if (st->fd >= 0 && fsync(st->fd) != 0) {
        return IKB_ERR_IO;
    }
    return IKB_OK;
}

static void populate_stdio_io(ikb_stdio_file_t *st, ikb_io_t *out_io) {
    out_io->read_at  = stdio_read_at;
    out_io->write_at = st->writable ? stdio_write_at : NULL;
    out_io->get_size = stdio_get_size;
    out_io->sync     = st->writable ? stdio_sync : NULL;
    out_io->ctx      = st;
}

ikb_err_t ikb_stdio_wrap_file(ikb_stdio_file_t *st, FILE *fp, bool writable, ikb_io_t *out_io) {
    if (st == NULL || fp == NULL || out_io == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    (void)fflush(fp);
    st->fp       = fp;
    st->fd       = fileno(fp);
    st->writable = writable;
    st->owns_fp  = false;
    populate_stdio_io(st, out_io);
    return IKB_OK;
}

ikb_err_t ikb_stdio_open_read(ikb_stdio_file_t *st, const char *path, ikb_io_t *out_io) {
    if (st == NULL || path == NULL || out_io == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(st, 0, sizeof(*st));
    st->fd = -1;

    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return (errno == ENOENT) ? IKB_ERR_NOT_FOUND : IKB_ERR_IO;
    }
    st->fp       = fp;
    st->fd       = fileno(fp);
    st->writable = false;
    st->owns_fp  = true;
    populate_stdio_io(st, out_io);
    return IKB_OK;
}

ikb_err_t ikb_stdio_open_rw(ikb_stdio_file_t *st, const char *path, bool truncate, ikb_io_t *out_io) {
    if (st == NULL || path == NULL || out_io == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(st, 0, sizeof(*st));
    st->fd = -1;

    int flags = O_RDWR | O_CREAT | (truncate ? O_TRUNC : 0);
    int fd = open(path, flags, 0644);
    if (fd < 0) {
        return IKB_ERR_IO;
    }
    FILE *fp = fdopen(fd, "r+b");
    if (fp == NULL) {
        (void)close(fd);
        return IKB_ERR_IO;
    }
    st->fp       = fp;
    st->fd       = fd;
    st->writable = true;
    st->owns_fp  = true;
    populate_stdio_io(st, out_io);
    return IKB_OK;
}

void ikb_stdio_close(ikb_stdio_file_t *st) {
    if (st == NULL) {
        return;
    }
    if (st->owns_fp && st->fp != NULL) {
        (void)fclose(st->fp);
    }
    st->fp = NULL;
    st->fd = -1;
    st->owns_fp = false;
}

/* -------------------------------------------------------------------------
 * Fixed and growable in-memory ikb_io_t adapters
 * ------------------------------------------------------------------------- */
static ikb_err_t mem_read_at(void *ctx, uint64_t offset, void *buf, size_t n) {
    ikb_mem_io_t *m = (ikb_mem_io_t *)ctx;
    if (offset > (uint64_t)m->size || (uint64_t)n > (uint64_t)m->size - offset) {
        return IKB_ERR_FORMAT;
    }
    if (n > 0u) {
        memcpy(buf, m->ro_data + (size_t)offset, n);
    }
    return IKB_OK;
}

static ikb_err_t mem_write_at(void *ctx, uint64_t offset, const void *buf, size_t n) {
    ikb_mem_io_t *m = (ikb_mem_io_t *)ctx;
    if (m->rw_data == NULL || offset > (uint64_t)m->cap || (uint64_t)n > (uint64_t)m->cap - offset) {
        return IKB_ERR_IO;
    }
    size_t end = (size_t)offset + n;
    if ((size_t)offset > m->size) {
        memset(m->rw_data + m->size, 0, (size_t)offset - m->size);
    }
    if (n > 0u) {
        memcpy(m->rw_data + (size_t)offset, buf, n);
    }
    if (end > m->size) {
        m->size = end;
    }
    return IKB_OK;
}

static ikb_err_t mem_get_size(void *ctx, uint64_t *out_size) {
    ikb_mem_io_t *m = (ikb_mem_io_t *)ctx;
    *out_size = (uint64_t)m->size;
    return IKB_OK;
}

void ikb_mem_io_init_ro(ikb_mem_io_t *m, const void *data, size_t size, ikb_io_t *out_io) {
    m->ro_data = (const uint8_t *)data;
    m->rw_data = NULL;
    m->size    = size;
    m->cap     = size;
    out_io->read_at  = mem_read_at;
    out_io->write_at = NULL;
    out_io->get_size = mem_get_size;
    out_io->sync     = NULL;
    out_io->ctx      = m;
}

void ikb_mem_io_init_rw(ikb_mem_io_t *m, void *data, size_t size, size_t cap, ikb_io_t *out_io) {
    m->ro_data = (const uint8_t *)data;
    m->rw_data = (uint8_t *)data;
    m->size    = size;
    m->cap     = cap;
    out_io->read_at  = mem_read_at;
    out_io->write_at = mem_write_at;
    out_io->get_size = mem_get_size;
    out_io->sync     = NULL;
    out_io->ctx      = m;
}

static ikb_err_t grow_read_at(void *ctx, uint64_t offset, void *buf, size_t n) {
    ikb_grow_io_t *g = (ikb_grow_io_t *)ctx;
    if (offset > (uint64_t)g->size || (uint64_t)n > (uint64_t)g->size - offset) {
        return IKB_ERR_FORMAT;
    }
    if (n > 0u) {
        memcpy(buf, g->data + (size_t)offset, n);
    }
    return IKB_OK;
}

static ikb_err_t grow_write_at(void *ctx, uint64_t offset, const void *buf, size_t n) {
    ikb_grow_io_t *g = (ikb_grow_io_t *)ctx;
    if (offset > (uint64_t)SIZE_MAX || (uint64_t)n > (uint64_t)SIZE_MAX - offset) {
        return IKB_ERR_LIMIT;
    }
    size_t end = (size_t)offset + n;
    if (end > g->cap) {
        size_t new_cap = (g->cap == 0u) ? 256u : g->cap;
        while (new_cap < end) {
            if (new_cap > SIZE_MAX / 2u) {
                new_cap = end;
                break;
            }
            new_cap *= 2u;
        }
        uint8_t *nb = (uint8_t *)realloc(g->data, new_cap);
        if (nb == NULL) {
            return IKB_ERR_NOMEM;
        }
        memset(nb + g->cap, 0, new_cap - g->cap);
        g->data = nb;
        g->cap  = new_cap;
    }
    if ((size_t)offset > g->size) {
        memset(g->data + g->size, 0, (size_t)offset - g->size);
    }
    if (n > 0u) {
        memcpy(g->data + (size_t)offset, buf, n);
    }
    if (end > g->size) {
        g->size = end;
    }
    return IKB_OK;
}

static ikb_err_t grow_get_size(void *ctx, uint64_t *out_size) {
    ikb_grow_io_t *g = (ikb_grow_io_t *)ctx;
    *out_size = (uint64_t)g->size;
    return IKB_OK;
}

void ikb_grow_io_init(ikb_grow_io_t *g, bool write_only, ikb_io_t *out_io) {
    memset(g, 0, sizeof(*g));
    g->write_only    = write_only;
    out_io->read_at  = write_only ? NULL : grow_read_at;
    out_io->write_at = grow_write_at;
    out_io->get_size = grow_get_size;
    out_io->sync     = NULL;
    out_io->ctx      = g;
}

void ikb_grow_io_free(ikb_grow_io_t *g) {
    if (g != NULL) {
        free(g->data);
        memset(g, 0, sizeof(*g));
    }
}

/* -------------------------------------------------------------------------
 * POSIX atomic file publish helper (design.md §6.3)
 * ------------------------------------------------------------------------- */
static char *dup_str_concat(const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    char *out = (char *)malloc(la + lb + 1u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, a, la);
    memcpy(out + la, b, lb + 1u);
    return out;
}

static ikb_err_t fsync_parent_dir(const char *file_path) {
    const char *slash = strrchr(file_path, '/');
    char *dir_path = NULL;
    if (slash == NULL) {
        dir_path = dup_str_concat(".", "");
    } else if (slash == file_path) {
        dir_path = dup_str_concat("/", "");
    } else {
        size_t dlen = (size_t)(slash - file_path);
        dir_path = (char *)malloc(dlen + 1u);
        if (dir_path != NULL) {
            memcpy(dir_path, file_path, dlen);
            dir_path[dlen] = '\0';
        }
    }
    if (dir_path == NULL) {
        return IKB_ERR_NOMEM;
    }

    int dfd = open(dir_path, O_RDONLY);
    free(dir_path);
    if (dfd < 0) {
        return IKB_ERR_IO;
    }
    int rc = fsync(dfd);
    (void)close(dfd);
    return (rc == 0) ? IKB_OK : IKB_ERR_IO;
}

ikb_err_t ikb_atomic_begin(ikb_atomic_file_t *af, const char *target_path, ikb_io_t *out_io) {
    if (af == NULL || target_path == NULL || target_path[0] == '\0' || out_io == NULL) {
        return IKB_ERR_INVALID_ARG;
    }
    memset(af, 0, sizeof(*af));
    af->file.fd = -1;

    af->target_path = dup_str_concat(target_path, "");
    af->tmp_path    = dup_str_concat(target_path, ".tmp");
    if (af->target_path == NULL || af->tmp_path == NULL) {
        free(af->target_path);
        free(af->tmp_path);
        memset(af, 0, sizeof(*af));
        return IKB_ERR_NOMEM;
    }

    ikb_err_t err = ikb_stdio_open_rw(&af->file, af->tmp_path, true, out_io);
    if (err != IKB_OK) {
        free(af->target_path);
        free(af->tmp_path);
        memset(af, 0, sizeof(*af));
        return err;
    }
    af->active = true;
    return IKB_OK;
}

ikb_err_t ikb_atomic_commit(ikb_atomic_file_t *af) {
    if (af == NULL || !af->active) {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_err_t err = stdio_sync(&af->file);
    ikb_stdio_close(&af->file);
    if (err != IKB_OK) {
        (void)unlink(af->tmp_path);
        free(af->target_path);
        free(af->tmp_path);
        memset(af, 0, sizeof(*af));
        return err;
    }

    if (rename(af->tmp_path, af->target_path) != 0) {
        (void)unlink(af->tmp_path);
        free(af->target_path);
        free(af->tmp_path);
        memset(af, 0, sizeof(*af));
        return IKB_ERR_IO;
    }

    err = fsync_parent_dir(af->target_path);
    free(af->target_path);
    free(af->tmp_path);
    memset(af, 0, sizeof(*af));
    return err;
}

void ikb_atomic_abort(ikb_atomic_file_t *af) {
    if (af == NULL) {
        return;
    }
    if (af->active) {
        ikb_stdio_close(&af->file);
        if (af->tmp_path != NULL) {
            (void)unlink(af->tmp_path);
        }
    }
    free(af->target_path);
    free(af->tmp_path);
    memset(af, 0, sizeof(*af));
}

ikb_err_t ikb_atomic_write_buf(const char *target_path, const void *data, size_t size) {
    ikb_atomic_file_t af;
    ikb_io_t io;
    ikb_err_t err = ikb_atomic_begin(&af, target_path, &io);
    if (err != IKB_OK) {
        return err;
    }
    if (size > 0u) {
        err = io.write_at(io.ctx, 0ull, data, size);
        if (err != IKB_OK) {
            ikb_atomic_abort(&af);
            return err;
        }
    }
    return ikb_atomic_commit(&af);
}

/* -------------------------------------------------------------------------
 * InkBook-scoped directory startup recovery scanner (design.md §6.3)
 * ------------------------------------------------------------------------- */
static bool ends_with_ci(const char *s, size_t slen, const char *suffix, size_t suflen) {
    if (slen <= suflen) {
        /* Require at least 1 character before .ikb/.ikc */
        return false;
    }
    return memcmp(s + (slen - suflen), suffix, suflen) == 0;
}

static bool path_exists(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0;
}

static char *join_dir_file(const char *dir, const char *name, size_t name_len) {
    size_t dlen = strlen(dir);
    bool need_slash = (dlen > 0u && dir[dlen - 1u] != '/');
    char *out = (char *)malloc(dlen + (need_slash ? 1u : 0u) + name_len + 1u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    size_t pos = dlen;
    if (need_slash) {
        out[pos++] = '/';
    }
    memcpy(out + pos, name, name_len);
    out[pos + name_len] = '\0';
    return out;
}

static bool validate_tmp_inkbook_file(const char *tmp_full_path, bool is_ikb) {
    ikb_stdio_file_t st;
    ikb_io_t io;
    if (ikb_stdio_open_read(&st, tmp_full_path, &io) != IKB_OK) {
        return false;
    }
    ikb_limits_t unlim;
    memset(&unlim, 0, sizeof(unlim));
    ikb_err_t err;
    if (is_ikb) {
        ikb_reader_t br;
        err = ikb_open(&br, &io, &unlim);
    } else {
        ikc_reader_t cr;
        err = ikc_open(&cr, &io, &unlim);
    }
    ikb_stdio_close(&st);
    return err == IKB_OK;
}

ikb_err_t ikb_recover_dir(const char *dir_path, ikb_recover_stats_t *out_stats) {
    if (dir_path == NULL || dir_path[0] == '\0') {
        return IKB_ERR_INVALID_ARG;
    }
    ikb_recover_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    bool mutated = false;

    /* Pass 1: process ONLY *.ikb.bak and *.ikc.bak */
    DIR *dir = opendir(dir_path);
    if (dir == NULL) {
        return (errno == ENOENT) ? IKB_ERR_NOT_FOUND : IKB_ERR_IO;
    }
    struct dirent *de = NULL;
    while ((de = readdir(dir)) != NULL) {
        const char *name = de->d_name;
        size_t nlen = strlen(name);
        if (!ends_with_ci(name, nlen, ".ikb.bak", 8u)
            && !ends_with_ci(name, nlen, ".ikc.bak", 8u)) {
            continue;
        }
        char *bak_path  = join_dir_file(dir_path, name, nlen);
        char *base_path = join_dir_file(dir_path, name, nlen - 4u); /* strip ".bak" */
        if (bak_path == NULL || base_path == NULL) {
            free(bak_path);
            free(base_path);
            (void)closedir(dir);
            return IKB_ERR_NOMEM;
        }
        if (path_exists(base_path)) {
            if (unlink(bak_path) == 0) {
                stats.bak_cleaned++;
                mutated = true;
            }
        } else {
            if (rename(bak_path, base_path) == 0) {
                stats.bak_rolled_back++;
                mutated = true;
            }
        }
        free(bak_path);
        free(base_path);
    }
    (void)closedir(dir);

    /* Pass 2: process ONLY *.ikb.tmp and *.ikc.tmp */
    dir = opendir(dir_path);
    if (dir == NULL) {
        return IKB_ERR_IO;
    }
    while ((de = readdir(dir)) != NULL) {
        const char *name = de->d_name;
        size_t nlen = strlen(name);
        bool is_ikb_tmp = ends_with_ci(name, nlen, ".ikb.tmp", 8u);
        bool is_ikc_tmp = ends_with_ci(name, nlen, ".ikc.tmp", 8u);
        if (!is_ikb_tmp && !is_ikc_tmp) {
            continue;
        }
        char *tmp_path  = join_dir_file(dir_path, name, nlen);
        char *base_path = join_dir_file(dir_path, name, nlen - 4u); /* strip ".tmp" */
        if (tmp_path == NULL || base_path == NULL) {
            free(tmp_path);
            free(base_path);
            (void)closedir(dir);
            return IKB_ERR_NOMEM;
        }
        if (!path_exists(base_path) && validate_tmp_inkbook_file(tmp_path, is_ikb_tmp)) {
            if (rename(tmp_path, base_path) == 0) {
                stats.tmp_published++;
                mutated = true;
            }
        } else {
            if (unlink(tmp_path) == 0) {
                stats.tmp_removed++;
                mutated = true;
            }
        }
        free(tmp_path);
        free(base_path);
    }
    (void)closedir(dir);

    if (mutated) {
        int dfd = open(dir_path, O_RDONLY);
        if (dfd >= 0) {
            (void)fsync(dfd);
            (void)close(dfd);
        }
    }

    if (out_stats != NULL) {
        *out_stats = stats;
    }
    return IKB_OK;
}
