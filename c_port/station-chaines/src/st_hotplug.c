/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Récepteurs branchés à chaud ou à froid (lot A, tranche 2). Voir st_hotplug.h. */
#define _XOPEN_SOURCE 700
#include "station/st_hotplug.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "gnss_codec/gc_frame.h"
#include "gnss_engine/ge_sbf.h"
#include "gnss_engine/ge_ubx.h"
#include "station/st_hub_run.h"
#include "station/st_notify.h"
#include "station/st_rinex_run.h"
#include "station/st_settings.h"
#include "../../station/src/st_util.h"

#define SCAN_EVERY_MS 3000
#define SETTLE_MS 1500
#define LISTEN_MS 2500
static const uint32_t BAUDS[7] = {115200, 460800, 921600, 230400, 38400, 57600, 9600};

/* ---- partie pure ------------------------------------------------------------------------- */

static size_t count_ubx(const uint8_t *b, size_t n)
{
    static const uint8_t classes[14] = {0x01, 0x02, 0x04, 0x05, 0x06, 0x09, 0x0A,
                                        0x0B, 0x0D, 0x10, 0x13, 0x21, 0x27, 0x28};
    size_t i = 0, k = 0;
    while (i + 8 <= n) {
        if (b[i] != 0xB5 || b[i + 1] != 0x62) {
            i++;
            continue;
        }
        size_t len = (size_t)b[i + 4] | (size_t)b[i + 5] << 8, end = i + 6 + len + 2;
        bool known = memchr(classes, b[i + 2], sizeof classes) != nullptr;
        if (!known || len > 8192 || end > n) {
            i++;
            continue;
        }
        uint8_t x = 0, y = 0;
        for (size_t j = i + 2; j < i + 6 + len; j++) {
            x = (uint8_t)(x + b[j]);
            y = (uint8_t)(y + x);
        }
        if (x == b[end - 2] && y == b[end - 1]) {
            k++;
            i = end;
        } else {
            i++;
        }
    }
    return k;
}

bool st_sniff_buf(const uint8_t *b, size_t n, st_sniff *s)
{
    *s = (st_sniff){.bytes = n};
    gc_framer fr;
    gc_framer_init(&fr);
    bool ok = gc_framer_push(&fr, b, n) == GC_OK;
    gc_frame f;
    while (ok && gc_framer_next_frame(&fr, &f) == GC_OK) {
        s->rtcm_frames++;
        uint16_t t = gc_frame_msg_type(f.raw, f.len);
        if ((t >= 1071 && t <= 1137) || (t >= 1001 && t <= 1004) || (t >= 1009 && t <= 1012)) s->has_observations = true;
    }
    gc_framer_free(&fr);
    s->ubx_frames = count_ubx(b, n);
    ge_ubx_deframer ud = {0};
    if (ge_ubx_deframer_push(&ud, b, n) != GC_OK) ok = false;
    uint8_t cl, id, *p = nullptr;
    size_t pn = 0;
    while (ok && ge_ubx_deframer_next(&ud, &cl, &id, &p, &pn) == GC_OK) {
        if (cl == 0x02 && id == 0x15) s->ubx_rawx++;
        free(p);
        p = nullptr;
    }
    ge_ubx_deframer_free(&ud);
    ge_sbf_deframer sd = {0};
    if (ge_sbf_deframer_push(&sd, b, n) != GC_OK) ok = false;
    ge_bytes blk = {0};
    while (ok && ge_sbf_deframer_next(&sd, &blk) == GC_OK) {
        s->sbf_blocks++;
        if (ge_sbf_block_id(blk.b, blk.n) == GE_SBF_MEAS_EPOCH) s->sbf_meas++;
        ge_bytes_free(&blk);
    }
    ge_sbf_deframer_free(&sd);
    if (s->ubx_rawx > 0 || s->sbf_meas > 0) s->has_observations = true;
    /* NMEA : lignes (CR ou LF) du texte « lossy », rognées, `$…*`. */
    ge_ds t = {0};
    st_utf8_lossy(&t, b, n);
    const char *x = t.s ? t.s : "";
    size_t a = 0;
    for (size_t i = 0; i <= t.len; i++) {
        if (i < t.len && x[i] != '\r' && x[i] != '\n') continue;
        ge_sv l = ge_sv_trim(ge_sv_of(x + a, i - a));
        if (l.n > 6 && l.p[0] == '$' && memchr(l.p, '*', l.n)) s->nmea_sentences++;
        a = i + 1;
    }
    if (t.oom) ok = false;
    ge_ds_free(&t);
    return ok;
}

const char *st_hotplug_classify(const st_sniff *s, bool *usable)
{
    *usable = true;
    if (s->rtcm_frames > 0 && s->has_observations) return "rtcm";
    if (s->ubx_rawx > 0) return "ubx";
    if (s->sbf_meas > 0) return "sbf";
    *usable = false;
    if (s->rtcm_frames > 0) return "rtcm";
    if (s->ubx_frames > 0) return "ubx";
    if (s->sbf_blocks > 0) return "sbf";
    if (s->nmea_sentences > 0) return "nmea";
    return nullptr;
}

void st_hotplug_device_key(ge_ds *d, const char *label)
{
    const char *k = nullptr;
    for (const char *p = label; (p = strstr(p, "-if")) != nullptr; p++) k = p;
    ge_ds_catn(d, label, k ? (size_t)(k - label) : strlen(label));
}

static bool has(const char *l, const char *w) { return strstr(l, w) != nullptr; }

const char *st_hotplug_model_hint(const char *label)
{
    char l[512];
    size_t n = strlen(label);
    if (n >= sizeof l) n = sizeof l - 1;
    for (size_t i = 0; i < n; i++) l[i] = (char)(label[i] >= 'A' && label[i] <= 'Z' ? label[i] + 32 : label[i]);
    l[n] = 0;
    if (has(l, "u-blox") || has(l, "ublox")) return "u-blox";
    if (has(l, "septentrio")) return "Septentrio";
    if (has(l, "unicore") || has(l, "um980") || has(l, "um982")) return "Unicore";
    if (has(l, "trimble")) return "Trimble";
    if (has(l, "ftdi")) return "adaptateur série FTDI";
    if (has(l, "cp210") || has(l, "silicon_labs")) return "adaptateur série CP210x";
    if (has(l, "1a86") || has(l, "ch340") || has(l, "ch34")) return "adaptateur série CH340";
    if (has(l, "prolific") || has(l, "pl2303")) return "adaptateur série PL2303";
    return nullptr;
}

bool st_hotplug_native_usb(const char *label, const char *target)
{
    const char *m = st_hotplug_model_hint(label);
    char l[512];
    size_t n = strlen(label);
    if (n >= sizeof l) n = sizeof l - 1;
    for (size_t i = 0; i < n; i++) l[i] = (char)(label[i] >= 'A' && label[i] <= 'Z' ? label[i] + 32 : label[i]);
    l[n] = 0;
    (void)m;
    return has(l, "u-blox") || has(l, "septentrio") || (target && has(target, "ttyACM"));
}

static bool taken(char *const *e, size_t n, const char *c)
{
    for (size_t i = 0; i < n; i++)
        if (strcmp(e[i], c) == 0) return true;
    return false;
}

void st_hotplug_chain_id(ge_ds *d, const char *label, char *const *existing, size_t n)
{
    const char *m = st_hotplug_model_hint(label);
    ge_ds base = {0};
    if (m && strcmp(m, "u-blox") == 0)
        ge_ds_cat(&base, "ublox");
    else if (m && strcmp(m, "Septentrio") == 0)
        ge_ds_cat(&base, "septentrio");
    else if (m && strcmp(m, "Unicore") == 0)
        ge_ds_cat(&base, "unicore");
    else if (m && strcmp(m, "Trimble") == 0)
        ge_ds_cat(&base, "trimble");
    else {
        ge_ds k = {0};
        st_hotplug_device_key(&k, label);
        const char *s = k.s ? k.s : "";
        const char *u = strrchr(s, '_');
        u = u ? u + 1 : s;
        char ser[13];
        size_t j = 0;
        for (; *u && j < 12; u++) {
            char c = *u;
            if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
                ser[j++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
        }
        ser[j] = 0;
        if (j)
            st_ds_printf(&base, "rx-%s", ser);
        else
            ge_ds_cat(&base, "recepteur");
        ge_ds_free(&k);
    }
    const char *b = base.s ? base.s : "";
    if (!taken(existing, n, b)) {
        ge_ds_cat(d, b);
    } else {
        for (unsigned k = 2;; k++) {
            ge_ds c = {0};
            st_ds_printf(&c, "%s%u", b, k);
            bool t = taken(existing, n, c.s ? c.s : "");
            if (!t) ge_ds_catn(d, c.s ? c.s : "", c.len);
            ge_ds_free(&c);
            if (!t) break;
        }
    }
    ge_ds_free(&base);
}

/* ---- DETECTED ---------------------------------------------------------------------------- */

typedef struct {
    char *path, *label, *at_utc, *model, *chain, *message;
    const char *state, *format;
    bool has_baud, observations;
    uint32_t baud;
} detected;

static void det_free(detected *d)
{
    free(d->path);
    free(d->label);
    free(d->at_utc);
    free(d->model);
    free(d->chain);
    free(d->message);
}

typedef struct {
    char *path, *label, *target;
} entry;

struct st_hotplug {
    struct event_base *base;
    char *config_path;
    st_mode mode;
    bool auto_add;
    void (*restart)(void *);
    void *arg;
    struct event *timer, *rd;
    detected *det;
    size_t n_det;
    entry *ents;
    size_t n_ents, cur;
    st_config cfg;
    bool has_cfg;
    char **known;
    size_t n_known;
    char **keys;
    size_t n_keys;
    /* écoute en cours */
    detected d;
    size_t baud_i, n_bauds;
    const uint32_t *bauds;
    int fd;
    uint8_t *buf;
    size_t blen;
    st_sniff last;
    int step; /* 0 balayage, 1 après le repos, 2 fin d'écoute, 3 relance */
};

static detected *det_find(st_hotplug *h, const char *path)
{
    for (size_t i = 0; i < h->n_det; i++)
        if (strcmp(h->det[i].path, path) == 0) return &h->det[i];
    return nullptr;
}

static void det_remove(st_hotplug *h, const char *path)
{
    detected *d = det_find(h, path);
    if (!d) return;
    det_free(d);
    size_t i = (size_t)(d - h->det);
    memmove(d, d + 1, (h->n_det - i - 1) * sizeof *d);
    h->n_det--;
}

static char *dupn(const char *s) { return s ? st_strdup(s) : nullptr; }

/* `set(d)` : copie gardée, rangée par chemin (BTreeMap). */
static void det_set(st_hotplug *h, const detected *src)
{
    det_remove(h, src->path);
    detected c = *src;
    c.path = dupn(src->path);
    c.label = dupn(src->label);
    c.at_utc = dupn(src->at_utc);
    c.model = dupn(src->model);
    c.chain = dupn(src->chain);
    c.message = dupn(src->message);
    detected *v = realloc(h->det, (h->n_det + 1) * sizeof *v);
    if (!v || !c.path) {
        det_free(&c);
        return;
    }
    h->det = v;
    size_t k = 0;
    while (k < h->n_det && strcmp(h->det[k].path, c.path) < 0) k++;
    memmove(&h->det[k + 1], &h->det[k], (h->n_det - k) * sizeof *h->det);
    h->det[k] = c;
    h->n_det++;
}

static sj *det_json(const detected *d)
{
    sj *o = sj_obj();
    if (o && sj_set(o, "path", sj_str(d->path)) && sj_set(o, "label", sj_str(d->label)) &&
        sj_set(o, "at_utc", sj_str(d->at_utc)) && sj_set(o, "state", sj_str(d->state)) &&
        sj_set(o, "format", d->format ? sj_str(d->format) : sj_null()) &&
        sj_set(o, "baud", d->has_baud ? sj_u64(d->baud) : sj_null()) &&
        sj_set(o, "observations", sj_bool(d->observations)) &&
        sj_set(o, "model", d->model ? sj_str(d->model) : sj_null()) &&
        sj_set(o, "chain", d->chain ? sj_str(d->chain) : sj_null()) &&
        sj_set(o, "message", sj_str(d->message ? d->message : "")))
        return o;
    sj_free(o);
    return nullptr;
}

sj *st_hotplug_detected(void *arg, const char *path)
{
    st_hotplug *h = arg;
    if (path) {
        detected *d = h ? det_find(h, path) : nullptr;
        return d ? det_json(d) : sj_null();
    }
    sj *a = sj_arr();
    for (size_t i = 0; a && h && i < h->n_det; i++) {
        sj *o = det_json(&h->det[i]);
        if (!o || !sj_push(a, o)) {
            sj_free(o);
            sj_free(a);
            return nullptr;
        }
    }
    return a;
}

/* ---- balayage ---------------------------------------------------------------------------- */

static void now_utc(char out[32])
{
    time_t t = time(nullptr);
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02dZ", (tm.tm_year + 1900) % 10000, (tm.tm_mon + 1) % 100,
             tm.tm_mday % 100, tm.tm_hour % 100, tm.tm_min % 100, tm.tm_sec % 100);
}

static void ents_free(st_hotplug *h)
{
    for (size_t i = 0; i < h->n_ents; i++) {
        free(h->ents[i].path);
        free(h->ents[i].label);
        free(h->ents[i].target);
    }
    free(h->ents);
    h->ents = nullptr;
    h->n_ents = 0;
    for (size_t i = 0; i < h->n_known; i++) free(h->known[i]);
    free(h->known);
    h->known = nullptr;
    h->n_known = 0;
    for (size_t i = 0; i < h->n_keys; i++) free(h->keys[i]);
    free(h->keys);
    h->keys = nullptr;
    h->n_keys = 0;
    if (h->has_cfg) st_config_free(&h->cfg);
    h->has_cfg = false;
}

static int ent_cmp(const void *a, const void *b) { return strcmp(((const entry *)a)->path, ((const entry *)b)->path); }

static const char *by_id_dir(void) { return getenv("STATION_SERIAL_BY_ID") ? getenv("STATION_SERIAL_BY_ID") : "/dev/serial/by-id"; }

static bool push_str(char ***v, size_t *n, const char *s)
{
    char **x = realloc(*v, (*n + 1) * sizeof *x);
    if (!x) return false;
    *v = x;
    x[*n] = st_strdup(s);
    if (!x[*n]) return false;
    (*n)++;
    return true;
}

static bool is_known(st_hotplug *h, const char *p)
{
    for (size_t i = 0; p && i < h->n_known; i++)
        if (strcmp(h->known[i], p) == 0) return true;
    return false;
}

static void next_entry(st_hotplug *h);

static void arm(st_hotplug *h, int step, unsigned ms)
{
    h->step = step;
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
    event_add(h->timer, &tv);
}

static void scan(st_hotplug *h)
{
    ents_free(h);
    const char *dir = by_id_dir();
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != nullptr) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            entry *v = realloc(h->ents, (h->n_ents + 1) * sizeof *v);
            if (!v) break;
            h->ents = v;
            ge_ds p = {0};
            st_ds_printf(&p, "%s%s%s", dir, dir[0] && dir[strlen(dir) - 1] == '/' ? "" : "/", e->d_name);
            char t[PATH_MAX];
            h->ents[h->n_ents++] = (entry){st_ds_take(&p), st_strdup(e->d_name), nullptr};
            entry *en = &h->ents[h->n_ents - 1];
            en->target = en->path && realpath(en->path, t) ? st_strdup(t) : nullptr;
        }
        closedir(d);
        if (h->n_ents) qsort(h->ents, h->n_ents, sizeof *h->ents, ent_cmp);
    }
    /* périphériques retirés : oubliés */
    for (size_t i = 0; i < h->n_det;) {
        bool here = false;
        for (size_t k = 0; k < h->n_ents && !here; k++) here = h->ents[k].path && strcmp(h->ents[k].path, h->det[i].path) == 0;
        if (here)
            i++;
        else
            det_remove(h, h->det[i].path);
    }
    ge_ds err = {0};
    if (st_config_load(h->config_path, &h->cfg, &err) != 0) {
        ge_ds_free(&err);
        arm(h, 3, SCAN_EVERY_MS);
        return;
    }
    ge_ds_free(&err);
    h->has_cfg = true;
    for (size_t i = 0; i < h->cfg.n_pipelines; i++) {
        const st_pipeline *p = &h->cfg.pipelines[i];
        for (size_t j = 0; j < p->n_inputs + p->n_outputs; j++) {
            const char *dev = j < p->n_inputs ? (p->inputs[j].kind == ST_IN_SERIAL ? p->inputs[j].device : nullptr)
                                              : (p->outputs[j - p->n_inputs].kind == ST_OUT_SERIAL
                                                     ? p->outputs[j - p->n_inputs].device
                                                     : nullptr);
            if (!dev) continue;
            char t[PATH_MAX];
            (void)push_str(&h->known, &h->n_known, realpath(dev, t) ? t : dev);
            (void)push_str(&h->known, &h->n_known, dev);
        }
    }
    for (size_t k = 0; k < h->n_ents; k++) {
        entry *e = &h->ents[k];
        if (!e->path || !e->label) continue;
        if (is_known(h, e->path) || is_known(h, e->target)) {
            ge_ds key = {0};
            st_hotplug_device_key(&key, e->label);
            (void)push_str(&h->keys, &h->n_keys, key.s ? key.s : "");
            ge_ds_free(&key);
        }
    }
    h->cur = 0;
    next_entry(h);
}

static void probe_baud(st_hotplug *h);

static void finish_entry(st_hotplug *h)
{
    det_set(h, &h->d);
    det_free(&h->d);
    h->d = (detected){0};
    h->cur++;
    next_entry(h);
}

static void next_entry(st_hotplug *h)
{
    for (; h->cur < h->n_ents; h->cur++) {
        entry *e = &h->ents[h->cur];
        if (!e->path || !e->label) continue;
        if (is_known(h, e->path) || is_known(h, e->target)) continue;
        if (det_find(h, e->path)) continue;
        const char *m = st_hotplug_model_hint(e->label);
        char at[32];
        now_utc(at);
        h->d = (detected){.path = st_strdup(e->path),
                          .label = st_strdup(e->label),
                          .at_utc = st_strdup(at),
                          .state = "probing",
                          .model = dupn(m),
                          .message = st_strdup("écoute en cours (rien n'est envoyé au périphérique)")};
        ge_ds key = {0};
        st_hotplug_device_key(&key, e->label);
        bool same = false;
        for (size_t i = 0; i < h->n_keys && !same; i++) same = strcmp(h->keys[i], key.s ? key.s : "") == 0;
        ge_ds_free(&key);
        if (same) {
            h->d.state = "same_device";
            free(h->d.message);
            h->d.message = st_strdup("autre port d'un récepteur déjà en service");
            det_set(h, &h->d);
            det_free(&h->d);
            h->d = (detected){0};
            continue;
        }
        det_set(h, &h->d);
        fprintf(stderr, "INFO [branchement] nouveau périphérique %s : écoute\n", e->label);
        bool native = st_hotplug_native_usb(e->label, e->target);
        h->bauds = BAUDS;
        h->n_bauds = native ? 1 : 7;
        h->baud_i = 0;
        h->last = (st_sniff){0};
        arm(h, 1, SETTLE_MS);
        return;
    }
    ents_free(h);
    arm(h, 3, SCAN_EVERY_MS);
}

static void probe_error(st_hotplug *h, const char *what, int e)
{
    entry *en = &h->ents[h->cur];
    h->d.state = "error";
    free(h->d.message);
    ge_ds m = {0};
    st_ds_printf(&m, "%s de %s : %s", what, en->path, strerror(e));
    h->d.message = st_ds_take(&m);
    finish_entry(h);
}

static void result(st_hotplug *h, bool has_baud, uint32_t baud);

static void listen_done(st_hotplug *h)
{
    if (h->rd) {
        event_free(h->rd);
        h->rd = nullptr;
    }
    if (h->fd >= 0) close(h->fd);
    h->fd = -1;
    st_sniff s;
    (void)st_sniff_buf(h->buf, h->blen, &s);
    free(h->buf);
    h->buf = nullptr;
    h->blen = 0;
    bool usable;
    if (st_hotplug_classify(&s, &usable)) {
        h->last = s;
        result(h, true, h->bauds[h->baud_i]);
        return;
    }
    h->last = s;
    h->baud_i++;
    if (h->baud_i < h->n_bauds)
        probe_baud(h);
    else
        result(h, false, 0);
}

static void on_read(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    st_hotplug *h = arg;
    uint8_t chunk[4096];
    ssize_t n = read(fd, chunk, sizeof chunk);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n < 0) {
        int e = errno;
        event_del(h->timer);
        event_free(h->rd);
        h->rd = nullptr;
        close(h->fd);
        h->fd = -1;
        free(h->buf);
        h->buf = nullptr;
        h->blen = 0;
        probe_error(h, "lecture", e);
        return;
    }
    if (n == 0) {
        event_del(h->timer);
        listen_done(h);
        return;
    }
    uint8_t *b = realloc(h->buf, h->blen + (size_t)n);
    if (b) {
        memcpy(b + h->blen, chunk, (size_t)n);
        h->buf = b;
        h->blen += (size_t)n;
    }
    if (h->blen >= 12 * 1024) {
        event_del(h->timer);
        listen_done(h);
    }
}

static int open_port(const char *dev, uint32_t baud)
{
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct termios t;
    speed_t sp;
    switch (baud) {
    case 9600: sp = B9600; break;
    case 38400: sp = B38400; break;
    case 57600: sp = B57600; break;
    case 115200: sp = B115200; break;
    case 230400: sp = B230400; break;
    case 460800: sp = B460800; break;
    default: sp = B921600; break;
    }
    if (ioctl(fd, TIOCEXCL) != 0 || tcgetattr(fd, &t) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    t.c_oflag &= ~(tcflag_t)OPOST;
    t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | CSTOPB);
    t.c_cflag |= CS8 | CLOCAL | CREAD;
    if (cfsetispeed(&t, sp) != 0 || cfsetospeed(&t, sp) != 0 || tcsetattr(fd, TCSANOW, &t) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

static void probe_baud(st_hotplug *h)
{
    int fd = open_port(h->ents[h->cur].path, h->bauds[h->baud_i]);
    if (fd < 0) {
        probe_error(h, "ouverture", -fd);
        return;
    }
    h->fd = fd;
    h->rd = event_new(h->base, fd, EV_READ | EV_PERSIST, on_read, h);
    if (h->rd) event_add(h->rd, nullptr);
    arm(h, 2, LISTEN_MS);
}

static void up(ge_ds *d, const char *s)
{
    for (; *s; s++) ge_ds_ch(d, (char)(*s >= 'a' && *s <= 'z' ? *s - 32 : *s));
}

static void result(st_hotplug *h, bool has_baud, uint32_t baud)
{
    entry *en = &h->ents[h->cur];
    bool usable;
    const char *format = st_hotplug_classify(&h->last, &usable);
    h->d.format = format;
    h->d.has_baud = has_baud;
    h->d.baud = baud;
    h->d.observations = usable;
    free(h->d.message);
    h->d.message = nullptr;
    ge_ds m = {0};
    if (!usable) {
        h->d.state = format ? "to_configure" : "not_gnss";
        if (format && strcmp(format, "nmea") == 0)
            ge_ds_cat(&m, "récepteur GNSS qui n'émet que du NMEA : Système › Récepteur, « Configurer mon récepteur » "
                          "(sortie RTCM ou brute)");
        else if (format)
            st_ds_printf(&m, "récepteur GNSS (%s) sans observations : Système › Récepteur, « Configurer mon récepteur »",
                         format);
        else
            ge_ds_cat(&m, "aucune donnée GNSS reconnue (autre appareil, ou récepteur muet à configurer)");
        fprintf(stderr, "INFO [branchement] %s : %s\n", en->label, m.s ? m.s : "");
        h->d.message = st_ds_take(&m);
        finish_entry(h);
        return;
    }
    ge_ds id = {0};
    char **ids = calloc(h->cfg.n_pipelines + 1, sizeof *ids);
    for (size_t i = 0; ids && i < h->cfg.n_pipelines; i++) ids[i] = h->cfg.pipelines[i].id;
    st_hotplug_chain_id(&id, en->label, ids, ids ? h->cfg.n_pipelines : 0);
    free(ids);
    h->d.chain = st_ds_take(&id);
    if (!h->auto_add) {
        h->d.state = "to_configure";
        st_ds_printf(&m, "récepteur GNSS (%s) détecté ; ajout automatique désactivé : Réglages, « Ajouter un récepteur »",
                     format ? format : "?");
        h->d.message = st_ds_take(&m);
        finish_entry(h);
        return;
    }
    /* `settings::rewrite(config_path, edition, ReceiverAdd { id, input: Serial { device, baud } })` */
    sj *c = sj_obj(), *in = sj_obj();
    bool ok = c && in && sj_set(in, "kind", sj_str("serial")) && sj_set(in, "device", sj_str(en->path)) &&
              sj_set(in, "baud", has_baud ? sj_u64(baud) : sj_null()) && sj_set(c, "op", sj_str("receiver_add")) &&
              sj_set(c, "id", sj_str(h->d.chain ? h->d.chain : "")) && sj_set(c, "input", in);
    if (!ok) sj_free(in);
    st_change ch;
    ge_ds backup = {0}, what = {0}, err = {0};
    int r = -2;
    if (ok && st_change_from_json(c, &ch)) {
        r = st_settings_rewrite(h->config_path, h->mode, &ch, &backup, &what, &err);
        st_change_free(&ch);
    }
    sj_free(c);
    if (r == 0) {
        const char *slash = strrchr(h->config_path, '/');
        char *base = slash ? st_strndup(h->config_path, (size_t)(slash - h->config_path)) : st_strdup("");
        ge_ds w = {0};
        const char *model = h->d.model;
        ge_ds_cat(&w, "récepteur branché détecté (");
        if (model) st_ds_printf(&w, "%s, ", model);
        up(&w, format ? format : "?");
        ge_ds_cat(&w, ", ");
        if (has_baud) st_ds_printf(&w, "%u bauds", (unsigned)baud);
        st_ds_printf(&w, ") : %s", what.s ? what.s : "");
        st_settings_journal_at(base ? base : "", w.s ? w.s : "", backup.s ? backup.s : "", -1);
        ge_ds msg = {0};
        st_ds_printf(&msg, "[branchement] %s ; relance de la station", w.s ? w.s : "");
        fprintf(stderr, "WARN %s\n", msg.s ? msg.s : "");
        st_hub_report("warning", "station_core::hotplug", msg.s ? msg.s : "");
        ge_ds n = {0}, key = {0};
        st_ds_printf(&n, "nouveau récepteur branché, chaîne « %s » ajoutée ; la station redémarre", h->d.chain);
        st_ds_printf(&key, "hotplug:%s", h->d.chain);
        st_notify_publish("receiver_added", key.s ? key.s : "", "info", n.s ? n.s : "");
        h->d.state = "added";
        h->d.message = st_ds_take(&w);
        det_set(h, &h->d);
        det_free(&h->d);
        h->d = (detected){0};
        ge_ds_free(&msg);
        ge_ds_free(&n);
        ge_ds_free(&key);
        free(base);
        ents_free(h);
        arm(h, 4, 2000);
    } else {
        h->d.state = "error";
        st_ds_printf(&m, "ajout refusé : %s", err.s ? err.s : "mémoire épuisée");
        h->d.message = st_ds_take(&m);
        ge_ds w = {0};
        st_ds_printf(&w, "[branchement] %s : %s", en->label, h->d.message);
        fprintf(stderr, "WARN %s\n", w.s ? w.s : "");
        st_hub_report("warning", "station_core::hotplug", w.s ? w.s : "");
        ge_ds_free(&w);
        finish_entry(h);
    }
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&err);
}

static void timer_cb(evutil_socket_t fd, short what, void *arg)
{
    (void)fd;
    (void)what;
    st_hotplug *h = arg;
    switch (h->step) {
    case 1: probe_baud(h); break;
    case 2: listen_done(h); break;
    case 4: h->restart(h->arg); break;
    default: scan(h); break;
    }
}

st_hotplug *st_hotplug_start(struct event_base *base, const char *config_path, st_mode mode, bool auto_add,
                             void (*restart)(void *), void *arg)
{
    st_hotplug *h = calloc(1, sizeof *h);
    if (!h) return nullptr;
    *h = (st_hotplug){.base = base, .mode = mode, .auto_add = auto_add, .restart = restart, .arg = arg, .fd = -1};
    h->config_path = st_strdup(config_path);
    h->timer = evtimer_new(base, timer_cb, h);
    if (!h->config_path || !h->timer) {
        st_hotplug_free(h);
        return nullptr;
    }
    arm(h, 0, 5000);
    return h;
}

void st_hotplug_free(st_hotplug *h)
{
    if (!h) return;
    if (h->timer) event_free(h->timer);
    if (h->rd) event_free(h->rd);
    if (h->fd >= 0) close(h->fd);
    free(h->buf);
    ents_free(h);
    det_free(&h->d);
    for (size_t i = 0; i < h->n_det; i++) det_free(&h->det[i]);
    free(h->det);
    free(h->config_path);
    free(h);
}
