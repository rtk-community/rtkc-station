/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Ce programme de banc seul lie le décodeur externe. Aucun service réseau. */
#include <stdio.h>
#include <string.h>
#include "station/st_route.h"
#include <rtklib.h>

typedef struct {
    rtcm_t decoder;
    int epochs, errors, signals;
    bool filtered;
} result;

static void decode(void *arg, const uint8_t *f, size_t n)
{
    result *r = arg;
    for (size_t j = 0; j < n; j++) {
        int rc = input_rtcm3(&r->decoder, f[j]);
        if (rc < 0) r->errors++;
        if (rc != 1) continue;
        r->epochs++;
        const obs_t *obs = &r->decoder.obs;
        if (obs->n <= 0) r->errors++;
        for (int i = 0; i < obs->n; i++) {
            if (r->filtered && satsys(obs->data[i].sat, nullptr) != SYS_GPS) r->errors++;
            for (int k = 0; k < NFREQ + NEXOBS; k++)
                if (obs->data[i].P[k] != 0 && obs->data[i].L[k] != 0) r->signals++;
        }
    }
}

static void ignore(void *arg, const uint8_t *f, size_t n)
{
    (void)arg;
    (void)f;
    (void)n;
}

static bool replay(const char *path, bool filter)
{
    static result r;
    static st_pipeline_status state;
    memset(&r, 0, sizeof r);
    memset(&state, 0, sizeof state);
    r.filtered = filter;
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    if (!init_rtcm(&r.decoder)) {
        fclose(in);
        return false;
    }
    uint16_t last = 1097;
    st_input src = {.kind = ST_IN_TCP};
    st_pipeline p = {.id = "test", .inputs = &src, .n_inputs = 1, .failover_after_s = 5,
                     .drop_types = &last, .n_drop = filter ? 1 : 0};
    st_config cfg = {.pipelines = &p, .n_pipelines = 1};
    st_router *router = st_router_new(&cfg, &p, &state, decode, ignore, &r);
    bool ok = router != nullptr;
    int64_t now = 100000;
    uint8_t frame[1029];
    while (ok) {
        size_t got = fread(frame, 1, 3, in);
        if (!got) break;
        if (got != 3) { ok = false; break; }
        size_t rest = (size_t)(frame[1] & 3) * 256 + frame[2] + 3;
        ok = got == 3 && frame[0] == 0xd3 && fread(frame + 3, 1, rest, in) == rest &&
             st_router_input(router, 0, 1, frame, rest + 3, now++);
    }
    ok = ok && !ferror(in) && st_router_timeout(router, now + 500);
    fclose(in);
    st_router_free(router);
    free_rtcm(&r.decoder);
    printf("%s, %d époques, %d signaux, %d erreurs\n", filter ? "GPS" : "GPS et Galileo",
           r.epochs, r.signals, r.errors);
    return ok && r.epochs == 8 && r.signals > 0 && !r.errors;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    bool full = replay(argv[1], false);
    bool filtered = replay(argv[1], true);
    return full && filtered ? 0 : 1;
}
