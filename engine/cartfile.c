/*
 * cartfile.c — files on the cartridge storage, see cartfile.h
 */
#include "cartfile.h"

static const a8_launch_t   *g_ctx;
static const a8_services_t *g_svc;
static a8_token_t           g_tok;      /* the file being written */
static uint32_t             g_off;
static uint8_t              g_open;

int cf_init(const a8_launch_t *desc)
{
    const a8_services_t *s = desc->svc;
    g_ctx = desc;
    g_svc = 0;
    g_open = 0;
    if (!s || s->version != 1 || s->size < 0x38 || !s->read || !s->create || !s->write
        || !s->commit || !s->abort || !s->mkdir || !s->list_dir)
        return 0;
    g_svc = s;
    return 1;
}

int cf_read(const char *path, uint32_t offset, uint8_t *buf, uint32_t len)
{
    int r;
    if (!g_svc) return CF_ERROR;
    r = g_svc->read(g_ctx, path, offset, buf, len);
    if (r == (int)len) return CF_OK;
    return r == CF_NOTFOUND ? CF_NOTFOUND : CF_ERROR;
}

/* creates all folders of a path; existing ones are fine */
static int make_folders(const char *path)
{
    char dir[CF_MAXPATH];
    for (uint32_t i = 0; path[i]; i++) {
        if (i >= CF_MAXPATH) return 0;
        if (i && path[i] == '/') {
            int r;
            dir[i] = 0;
            r = g_svc->mkdir(g_ctx, dir);
            if (r < 0 && r != CF_EXISTS) return 0;
        }
        dir[i] = path[i];
    }
    return 1;
}

int cf_create(const char *path, uint32_t size)
{
    int r;
    if (!g_svc || g_open) return CF_ERROR;
    r = g_svc->create(g_ctx, path, size, 0, 1, &g_tok);
    if (r == CF_NOTFOUND) {                     /* the folder does not exist yet */
        if (!make_folders(path)) return CF_ERROR;
        r = g_svc->create(g_ctx, path, size, 0, 1, &g_tok);
    }
    if (r < 0) return CF_ERROR;
    g_open = 1;
    g_off = 0;
    return CF_OK;
}

void cf_cancel(void)
{
    if (g_open) g_svc->abort(g_ctx, g_tok);     /* harmless if already aborted */
    g_open = 0;
}

int cf_append(const uint8_t *buf, uint32_t len)
{
    if (!g_open) return CF_ERROR;
    if (g_svc->write(g_ctx, g_tok, g_off, buf, len) < 0) {
        cf_cancel();
        return CF_ERROR;
    }
    g_off += len;
    return CF_OK;
}

int cf_commit(void)
{
    if (!g_open) return CF_ERROR;
    if (g_svc->commit(g_ctx, g_tok) < 0) {
        cf_cancel();
        return CF_ERROR;
    }
    g_open = 0;
    return CF_OK;
}

int cf_write(const char *path, const uint8_t *buf, uint32_t len)
{
    if (cf_create(path, len) != CF_OK || cf_append(buf, len) != CF_OK) return CF_ERROR;
    return cf_commit();
}

int cf_list(const char *path, uint32_t start, a8_dirent_t *ent, uint32_t max)
{
    if (!g_svc) return CF_ERROR;
    return g_svc->list_dir(g_ctx, path, start, ent, max);
}
