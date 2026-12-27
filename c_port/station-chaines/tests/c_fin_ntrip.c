/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "c_pairs.h"
#include <errno.h>

/* Deux époques, dont la seconde contient une 1230 entre les deux MSM. */
static bool replay(struct event_base *base, peer *in, peer *raw, peer *filtered)
{
    uint8_t input[122], copy[122], out[66], pl[22] = {0x43, 0x50, 7};
    const uint8_t bias[4] = {0x4c, 0xe0, 7, 0};
    size_t n = 0, len;
    for (int i = 0; i < 2; i++) {
        pl[0] = 0x43;
        pl[1] = 0x50;
        pl[6] = (uint8_t)(2 + 4 * i);
        if (gc_encode_frame(pl, sizeof pl, input + n, sizeof input - n, &len) != GC_OK) return false;
        n += len;
        if (i) {
            if (gc_encode_frame(bias, sizeof bias, input + n, sizeof input - n, &len) != GC_OK) return false;
            n += len;
        }
        pl[0] = 0x44;
        pl[1] = 0x90;
        pl[6] &= 0xfd;
        if (gc_encode_frame(pl, sizeof pl, input + n, sizeof input - n, &len) != GC_OK) return false;
        n += len;
    }
    /* La première époque ouvre les deux sessions. Intercaler la 1230 en
     * régime établi pour la distinguer des références de démarrage. */
    if (n != sizeof input || !connected(base, in, false) ||
        send(in->fd, input, 56, MSG_NOSIGNAL) != 56 ||
        !connected(base, raw, true) || !connected(base, filtered, true) ||
        !read_bytes(base, raw, copy, 56) || !read_bytes(base, filtered, out, 28) ||
        send(in->fd, input + 56, n - 56, MSG_NOSIGNAL) != (ssize_t)(n - 56) ||
        !read_bytes(base, raw, copy + 56, sizeof copy - 56) ||
        !read_bytes(base, filtered, out + 28, sizeof out - 28)) return false;
    if (!memcmp(input, copy, n)) c_ok();
    else c_fail("NTRIP sans filtre", "trames identiques à l'octet");
    if (!memcmp(out + 28, input + 84, 10)) c_ok();
    else c_fail("NTRIP filtrée", "1230 intacte devant le MSM retenu");
    for (int i = 0; i <= 38; i += 38) {
        const uint8_t *f = out + i;
        if (gc_frame_msg_type(f, 28) == 1077 && !(f[9] & 2) && !gc_crc24q(f, 28)) c_ok();
        else c_fail("NTRIP filtrée", "1077 finale avec CRC valide");
    }
    /* Dépasser le délai de retenue afin de détecter un doublon tardif. */
    for (int i = 0; i < 200; i++) pump(base);
    return recv(raw->fd, copy, 1, MSG_DONTWAIT) < 0 && errno == EAGAIN &&
           recv(filtered->fd, out, 1, MSG_DONTWAIT) < 0 && errno == EAGAIN;
}

void c_fin_ntrip(void);
void c_fin_ntrip(void)
{
    char dir[] = "/tmp/c-msm-XXXXXX", toml[768];
    peer in = {-1, -1, 0}, raw = {-1, -1, 0}, filtered = {-1, -1, 0};
    bool ok = false;
    st_mode_herite_set(false);
    if (!mkdtemp(dir) || !listen_local(&in) || !listen_local(&raw) || !listen_local(&filtered)) goto end;
    snprintf(toml, sizeof toml, "[[pipeline]]\nid=\"base\"\n[[pipeline.input]]\n"
             "kind=\"tcp\"\naddress=\"127.0.0.1:%u\"\n[[pipeline.output]]\n"
             "kind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\nport=%u\nmountpoint=\"A\"\n"
             "[[pipeline.output]]\nkind=\"ntrip\"\nversion=1\nhost=\"127.0.0.1\"\n"
             "port=%u\nmountpoint=\"B\"\ndrop_types=[1097]\n", in.port, raw.port, filtered.port);
    st_config cfg;
    if (!st_config_parse(toml, strlen(toml), &cfg)) goto end;
    struct event_base *base = event_base_new();
    st_shared *sh = base ? st_shared_new(&cfg, dir, ST_EDITION_STATION, 0) : nullptr;
    st_chaines_opts opts = {0};
    st_chaines *ch = sh ? st_chaines_start(base, &cfg, dir, sh, &opts) : nullptr;
    ok = ch && replay(base, &in, &raw, &filtered);
    stop_local(base, ch, sh);
    st_config_free(&cfg);
end:
    close_local(&in);
    close_local(&raw);
    close_local(&filtered);
    rmdir(dir);
    st_mode_herite_set(true);
    if (ok) c_ok();
    else c_fail("Fin MSM", "une entrée TCP, deux sorties NTRIP, aucune trame en trop");
}
