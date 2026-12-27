/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "c_pairs.h"

static bool sent_once(st_shared *sh)
{
    sj *v = st_shared_rtcm(sh);
    const sj *types = sj_get(sj_at(sj_get(v, "outputs"), 0), "types");
    bool ok = false;
    for (size_t i = 0; i < sj_len(types); i++) {
        const sj *item = sj_at(types, i);
        const char *state;
        size_t len;
        uint64_t type, count;
        if (sj_as_u64(sj_get(item, "type"), &type) && type == 1077)
            ok = sj_as_u64(sj_get(item, "sent"), &count) && count == 1 &&
                 sj_as_str(sj_get(item, "state"), &state, &len) && len == 4 && !memcmp(state, "sent", 4);
    }
    sj_free(v);
    return ok;
}

static bool replay(struct event_base *base, st_chaines *ch, st_shared *sh, peer *in, peer *out)
{
    uint8_t pl[22] = {0x43, 0x50, 7, 0, 0, 15, 160}, frame[28], got[28];
    size_t n;
    if (!connected(base, in, false) || gc_encode_frame(pl, sizeof pl, frame, sizeof frame, &n) != GC_OK ||
        send(in->fd, frame, n, MSG_NOSIGNAL) != (ssize_t)n || !connected(base, out, true) ||
        !read_bytes(base, out, got, n) || memcmp(frame, got, n) || !sent_once(sh)) return false;

    /* Après la coupure du caster, seule la 1097 est encore produite. */
    struct linger rst = {1, 0};
    if (setsockopt(out->fd, SOL_SOCKET, SO_LINGER, &rst, sizeof rst)) return false;
    close(out->fd);
    out->fd = -1;
    pl[0] = 0x44;
    pl[1] = 0x90;
    if (gc_encode_frame(pl, sizeof pl, frame, sizeof frame, &n) != GC_OK) return false;
    st_output_status *status = st_shared_output_mut(sh, 0, 0);
    for (int i = 0; i < 1000 && !status->has_next_retry_ms; i++) {
        if (i % 20 == 0 && send(in->fd, frame, n, MSG_NOSIGNAL) != (ssize_t)n) return false;
        pump(base);
    }
    if (st_chaines_reconnect_now(ch) != 1) return false;
    pump(base); /* Réabonner la sortie avant de produire la mesure suivante. */
    if (send(in->fd, frame, n, MSG_NOSIGNAL) != (ssize_t)n ||
        !connected(base, out, true) || !read_bytes(base, out, got, n) || memcmp(frame, got, n) ||
        status->sessions != 2) return false;
    if (sent_once(sh)) c_ok();
    else c_fail("Vigie après reconnexion", "1077 envoyée une fois, état sent");
    return true;
}

void c_vigie_reprise(void);
void c_vigie_reprise(void)
{
    char dir[] = "/tmp/c-vigie-XXXXXX", toml[512];
    peer in = {-1, -1, 0}, out = {-1, -1, 0};
    bool ok = false;
    st_mode_herite_set(false);
    if (!mkdtemp(dir) || !listen_local(&in) || !listen_local(&out)) goto end;
    snprintf(toml, sizeof toml, "[[pipeline]]\nid=\"base\"\n[[pipeline.input]]\n"
             "kind=\"tcp\"\naddress=\"127.0.0.1:%u\"\n[[pipeline.output]]\n"
             "kind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\nport=%u\nmountpoint=\"B\"\n",
             in.port, out.port);
    st_config cfg;
    if (!st_config_parse(toml, strlen(toml), &cfg)) goto end;
    struct event_base *base = event_base_new();
    st_shared *sh = base ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts opts = {0};
    st_chaines *ch = sh ? st_chaines_start(base, &cfg, dir, sh, &opts) : nullptr;
    ok = ch && replay(base, ch, sh, &in, &out);
    stop_local(base, ch, sh);
    st_config_free(&cfg);
end:
    close_local(&in);
    close_local(&out);
    rmdir(dir);
    st_mode_herite_set(true);
    if (ok) c_ok();
    else c_fail("Vigie", "deux sessions NTRIP avec réception de 1077 puis 1097");
}
