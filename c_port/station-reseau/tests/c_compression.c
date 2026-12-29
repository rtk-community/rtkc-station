/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "gc_test/harness.h"
#include "station/st_api.h"
#include "station/st_shared.h"
#include "station/st_vigie_ui.h"
#include <event2/event.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct { const char *encoding, *tag; } fields;
static const char *field(const void *ctx, const char *name)
{
    const fields *f = ctx;
    if (!strcmp(name, "accept-encoding")) return f->encoding;
    if (!strcmp(name, "if-none-match")) return f->tag;
    return nullptr;
}

static bool has(const st_resp *r, const char *key, const char *value)
{
    for (size_t i = 0; i < r->nh; ++i)
        if (!strcmp(r->h[i].name, key)) return value && !strcmp(r->h[i].value, value);
    return !value;
}

static void check(st_api *api, const st_web_file *file, const char *method, fields f, int status, bool gz)
{
    st_req req = {.method = method, .path = "/vigie/accueil.html", .peer_ip = "127.0.0.1",
                  .body = "", .header = field, .hctx = &f};
    st_resp r;
    st_api_handle(api, &req, &r);
    bool ok = r.status == status && has(&r, "vary", "Accept-Encoding") &&
              has(&r, "content-encoding", gz ? "gzip" : nullptr) &&
              has(&r, "etag", status == 406 ? nullptr : gz ? file->gzip_etag : file->etag);
    size_t size = gz ? file->size : file->original;
    if (status != 200) ok &= !r.body.len;
    else if (!strcmp(method, "HEAD")) ok &= !r.body.len && r.web_head_size == size;
    else {
        unsigned char *p = gz ? nullptr : st_web_decode(file);
        const unsigned char *data = gz ? file->gzip : p;
        ok &= data && r.body.len == size && !memcmp(data, r.body.s, size);
        free(p);
    }
    C_CHECK(ok, "négociation, corps, Vary et ETag par représentation");
    st_resp_free(&r);
}

void run_c_compression(void);
void run_c_compression(void)
{
    const char *names[] = {"polices/BricolageGrotesque-variable.ttf", "polices/OFL-BricolageGrotesque.txt"};
    for (size_t i = 0; i < 2; i++) {
        const st_web_file *a = st_web_find(names[i], true), *b = st_web_find(names[i], false);
        C_CHECK(a && b && a->gzip == b->gzip, "police et licence partagées entre interfaces");
    }
    const st_web_file *file = st_web_find("accueil.html", true);
    C_CHECK(file && file->size < file->original && strcmp(file->etag, file->gzip_etag), "deux variantes distinctes");
    if (!file) return;
    st_web_file bad = *file;
    bad.size--;
    C_CHECK(!st_web_decode(&bad), "gzip tronqué refusé");
    bad.original = 1024 * 1024 + 1;
    C_CHECK(!st_web_decode(&bad), "ressource au-delà de la borne refusée");
    char dir[] = "/tmp/c-ui-XXXXXX", path[96], list[100];
    const char toml[] = "version=1\n[station]\nauto_receivers=true\n";
    st_config cfg;
    bool ok = mkdtemp(dir) && st_config_parse(toml, strlen(toml), &cfg);
    C_CHECK(ok, "configuration temporaire du banc HTTP");
    if (!ok) return;
    snprintf(path, sizeof path, "%s/station.toml", dir);
    struct event_base *base = event_base_new();
    st_shared *shared = st_shared_new(&cfg, dir, ST_EDITION_STATION, 0);
    st_api *api = base && shared ? st_api_new(base, &cfg, path, ST_EDITION_STATION, shared) : nullptr;
    C_CHECK(api != nullptr, "API pour le banc HTTP");
    if (api) {
        snprintf(list, sizeof list, "\"a,b\", W/%s", file->gzip_etag);
        check(api, file, "GET", (fields){0}, 200, false);
        check(api, file, "GET", (fields){"gzip;q=0, *", nullptr}, 200, false);
        check(api, file, "GET", (fields){"gzip;q=1.1", nullptr}, 200, false);
        check(api, file, "GET", (fields){"gzip;q=0.2, identity;q=0.9", nullptr}, 200, false);
        check(api, file, "GET", (fields){"br, GZip", file->etag}, 200, true);
        check(api, file, "GET", (fields){"*", list}, 304, true);
        check(api, file, "GET", (fields){"*;q=0", nullptr}, 406, false);
        check(api, file, "HEAD", (fields){"gzip", nullptr}, 200, true);
        check(api, file, "HEAD", (fields){"", file->gzip_etag}, 200, false);
        check(api, file, "HEAD", (fields){"identity", "*"}, 304, false);
        st_api_free(api);
    }
    if (shared) st_shared_free(shared);
    if (base) event_base_free(base);
    st_config_free(&cfg);
    rmdir(dir);
}
