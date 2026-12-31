/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "c_pairs.h"
#include "gnss_codec/gc_time.h"

static bool compare(st_shared *sh, bool debut)
{
    sj *v = st_shared_rtcm(sh);
    const sj *a = sj_get(v, "corrections");
    const sj *x = sj_get(sj_at(a, 0), "correction_age_ms");
    const sj *y = sj_get(sj_at(a, 1), "correction_age_ms");
    const sj *f = sj_get(sj_at(a, 0), "rtcm_age_ms");
    const sj *g = sj_get(sj_at(a, 1), "rtcm_age_ms");
    int64_t t, u, v1, v2;
    bool ok = sj_len(a) == 2 && x && y && f && g &&
              (debut ? sj_is_null(x) && sj_is_null(y) && sj_is_null(f) && sj_is_null(g) :
               sj_as_i64(x, &t) && t >= 0 && sj_as_i64(y, &u) && u >= t + 90 &&
               sj_as_i64(f, &v1) && v1 >= 0 && t >= v1 + 90 &&
               sj_as_i64(g, &v2) && v2 >= 0 && u >= v2 + 90);
    sj_free(v);
    return ok;
}

static bool replay_age(struct event_base *base, st_shared *sh, peer *in, peer *a, peer *b)
{
    if (!connected(base, in, false)) return false;
    bool debut = compare(sh, true);
    for (int i = 0; i < 3; i++) {
        uint8_t pl[22] = {0x43, 0x50, 7}, f[32], got[32];
        uint32_t t = (uint32_t)gc_gps_tow_ms(gc_now_unix_ms() - (i ? 100 : 60000)) << 2;
        for (int j = 0; j < 4; j++) pl[3 + j] = (uint8_t)(t >> (24 - j * 8));
        if (i) for (int j = 0; j < 125; j++) pump(base);
        if (i == 1) {
            pl[0] = 0x44;
            pl[1] = 0x90; /* 1097 écartée sur la deuxième sortie */
        } else if (i == 2) {
            pl[0] = 0x3e;
            pl[1] = 0xd0; /* 1005 : ne rajeunit aucune mesure */
        }
        size_t n;
        if (gc_encode_frame(pl, i == 2 ? 19 : sizeof pl, f, sizeof f, &n) != GC_OK ||
            send(in->fd, f, n, MSG_NOSIGNAL) != (ssize_t)n) return false;
        if (!i && (!connected(base, a, true) || !connected(base, b, true))) return false;
        if (!read_bytes(base, a, got, n) || memcmp(f, got, n) ||
            (i != 1 && (!read_bytes(base, b, got, n) || memcmp(f, got, n)))) return false;
    }
    for (int i = 0; i < 50; i++) pump(base);
    /* Les écritures ont réellement quitté les files locales. La référence 1005
     * et la 1097 écartée sur B ne comptent pas dans le journal des relèves. */
    sj *liste = st_shared_releves(sh);
    const sj *e = sj_at(liste, 0), *outs = sj_get(e, "outputs");
    uint64_t active, x, y;
    bool releve = sj_as_u64(sj_get(e, "to"), &active) && active == 1 && sj_len(sj_get(e, "inputs")) == 2 &&
                  sj_len(outs) == 2 && sj_as_u64(sj_get(sj_at(outs, 0), "writes"), &x) && x == 2 &&
                  sj_as_u64(sj_get(sj_at(outs, 1), "writes"), &y) && y == 1;
    sj_free(liste);
    if (releve) c_ok();
    else c_fail("Relèves", "entrée active après les éphémérides, deux écritures sur A et une sur B");
    return debut && compare(sh, false);
}

void c_age_sortie(void);
void c_age_sortie(void)
{
    char dir[] = "/tmp/c-age-XXXXXX", toml[768];
    peer in = {-1, -1, 0}, a = {-1, -1, 0}, b = {-1, -1, 0}, ephem = {-1, -1, 0}, secours = {-1, -1, 0};
    bool ok = false;
    st_mode_herite_set(false);
    if (!mkdtemp(dir) || !listen_local(&in) || !listen_local(&a) || !listen_local(&b)) goto end;
    if (!listen_local(&ephem) || !listen_local(&secours)) goto end;
    snprintf(toml, sizeof toml, "[[pipeline]]\nid=\"base\"\n[[pipeline.input]]\n"
             "kind=\"tcp\"\naddress=\"127.0.0.1:%u\"\nrole=\"ephemeris\"\n[[pipeline.input]]\n"
             "kind=\"tcp\"\naddress=\"127.0.0.1:%u\"\n[[pipeline.input]]\n"
             "kind=\"tcp\"\naddress=\"127.0.0.1:%u\"\n[[pipeline.output]]\n"
             "kind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\nport=%u\nmountpoint=\"A\"\n"
             "[[pipeline.output]]\nkind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\n"
             "port=%u\nmountpoint=\"B\"\ndrop_types=[1097]\n", ephem.port, in.port, secours.port, a.port, b.port);
    st_config cfg;
    if (!st_config_parse(toml, strlen(toml), &cfg)) goto end;
    struct event_base *base = event_base_new();
    st_shared *sh = base ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts opts = {0};
    st_chaines *ch = sh ? st_chaines_start(base, &cfg, dir, sh, &opts) : nullptr;
    ok = ch && replay_age(base, sh, &in, &a, &b);
    stop_local(base, ch, sh);
    st_config_free(&cfg);
end:
    close_local(&in);
    close_local(&ephem);
    close_local(&secours);
    close_local(&a);
    close_local(&b);
    rmdir(dir);
    st_mode_herite_set(true);
    if (ok) c_ok();
    else c_fail("Vigie", "aucune écriture, puis âges des observations et des dernières trames distincts après la 1005");
}
