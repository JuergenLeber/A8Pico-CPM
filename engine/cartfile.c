/*
 * cartfile.c — small files on the cartridge storage, see cartfile.h
 */
#include "cartfile.h"

static const a8_launch_t   *g_ctx;
static const a8_services_t *g_svc;

int cf_init(const a8_launch_t *desc)
{
    const a8_services_t *s = desc->svc;
    g_ctx = desc;
    g_svc = 0;
    if (!s || s->version != 1 || s->size < 0x38 || !s->read || !s->create || !s->write
        || !s->commit || !s->abort || !s->mkdir)
        return 0;
    g_svc = s;
    return 1;
}

int cf_read(const char *path, uint8_t *buf, uint32_t len)
{
    int r;
    if (!g_svc) return CF_ERROR;
    r = g_svc->read(g_ctx, path, 0, buf, len);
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

int cf_write(const char *path, const uint8_t *buf, uint32_t len)
{
    a8_token_t tok = { 0, 0 };
    int r;
    if (!g_svc) return CF_ERROR;
    r = g_svc->create(g_ctx, path, len, 0, 1, &tok);
    if (r == CF_NOTFOUND) {                     /* the folder does not exist yet */
        if (!make_folders(path)) return CF_ERROR;
        r = g_svc->create(g_ctx, path, len, 0, 1, &tok);
    }
    if (r < 0) return CF_ERROR;
    if (g_svc->write(g_ctx, tok, 0, buf, len) < 0 || g_svc->commit(g_ctx, tok) < 0) {
        g_svc->abort(g_ctx, tok);               /* harmless if already aborted */
        return CF_ERROR;
    }
    return CF_OK;
}
