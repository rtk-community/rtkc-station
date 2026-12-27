/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../../station-rinex/src/st_declare.c"
#include <assert.h>
#include <string.h>

static void received(void *arg, int rc, sj *v, const char *err)
{
    assert(rc != 0 && !v && err);
    if (rc == ST_DECLARE_REFUSED) {
        assert(strstr(err, "motif_essai"));
        assert(strstr(err, "HTTP 403") || strstr(err, "HTTP 412"));
    }
    *(bool *)arg = true;
}

static int check(uint16_t code, bool definite, bool query)
{
    char id[24];
    snprintf(id, sizeof(id), "pipe%u%s", (unsigned)code, query ? "q" : "");
    st_ijournal j;
    ge_ds e = {0};
    assert(!st_ijournal_open(&j, ".", id, &e));
    const char body[] = "{\"mountpoint\":\"DEMO\",\"expected_reference_generation\":3}";
    st_intent in = {.key = "00000000-0000-4000-8000-000000000001", .pipeline = id,
                    .hub = "https://example.invalid", .instance = "demo", .mountpoint = "DEMO",
                    .reference_generation = 3, .source_generation = 1, .body = sj_parse(body, strlen(body)),
                    .config_sha256 = "0000000000000000000000000000000000000000000000000000000000000000"};
    assert(!st_ijournal_begin(&j, &in, &e));
    bool done = false;
    declare_t *d = calloc(1, sizeof(*d));
    assert(d);
    *d = (declare_t){.j = &j, .cb = received, .arg = &done};
    st_hub_reply reply = {.has_http = code != 0, .http = code, .code = "motif_essai"};
    if (query) lookup_done(d, &reply);
    else post_done(d, &reply);
    assert(done);
    st_ijournal_close(&j);
    assert(!st_ijournal_open(&j, ".", id, &e));
    in.key = "00000000-0000-4000-8000-000000000002";
    bool retry = st_ijournal_begin(&j, &in, &e) == 0;
    st_ijournal_close(&j);
    sj_free(in.body);
    ge_ds_free(&e);
    printf("Déclaration %u %s\n", (unsigned)code, retry == definite ? "OK" : "ECHEC");
    return retry == definite ? 0 : 1;
}

int main(void)
{
    return check(403, true, false) + check(412, true, false) + check(500, false, false) +
           check(0, false, false) + check(409, false, false) + check(403, false, true) +
           check(412, false, true);
}
