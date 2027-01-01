/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Récepteurs branchés à chaud ou à froid (lot A, tranche 2). Voir st_hotplug.h. */
#define _XOPEN_SOURCE 700
#include "station/st_hotplug.h"

#include <dirent.h>
#include <sys/file.h>
#include <sys/stat.h>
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
#include "station/st_horloge.h"
#include "station/st_settings.h"
#include "station/st_rinex_run.h"
#include "../../station/src/st_util.h"

#define SCAN_EVERY_MS 3000
#define SETTLE_MS 1500
#define LISTEN_MS 2500
#define OBSERVATIONS_MS 35000
#define CLASSIFY_BYTES (12 * 1024)
#define MAX_BYTES (256 * 1024)
#define RETRY_MS 60000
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

bool st_hotplug_native_label(const char *label)
{
    const char *m = st_hotplug_model_hint(label);
    return m && (!strcmp(m, "u-blox") || !strcmp(m, "Septentrio"));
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
    const char *state, *format, *reason;
    bool initial;
    int64_t retry_at;
    dev_t device, fs;
    ino_t ino;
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

typedef st_serial_entry entry;

struct st_hotplug {
    struct event_base *base;
    char *config_path;
    st_mode mode;
    bool initial;
    void (*restart)(void *);
    void *arg;
    struct event *timer, *rd;
    detected *det;
    size_t n_det;
    entry *ents;
    size_t n_ents, cur;
    st_config cfg;
    bool has_cfg;
    /* écoute en cours */
    detected d;
    size_t baud_i, n_bauds;
    uint32_t bauds[8];
    struct termios original;
    bool restore_terminal;
    int fd;
    uint8_t *buf;
    size_t blen, threshold;
    int64_t started;
    bool extended;
    st_sniff last;
    int step; /* 0 ou 3 balayage, 1 après le repos, 2 fin d’écoute, 4 relance */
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
    detected *v = c.path && c.label && c.at_utc ? realloc(h->det, (h->n_det + 1) * sizeof *v) : nullptr;
    if (!v) {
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
        (!d->initial || sj_set(o, "reason", d->reason ? sj_str(d->reason) : sj_null())) &&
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
    st_serial_entries_free(h->ents, h->n_ents);
    h->ents = nullptr;
    h->n_ents = 0;
    if (h->has_cfg) st_config_free(&h->cfg);
    h->has_cfg = false;
}

static void arm(st_hotplug *h, int step, unsigned ms)
{
    h->step = step;
    struct timeval tv = {(time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000};
    event_add(h->timer, &tv);
}

static bool new_station(const st_config *cfg)
{
    return !cfg->n_pipelines && cfg->has_auto_receivers && cfg->auto_receivers && !cfg->n_hub;
}

/* Inclut les entrées et les sorties, même suspendues, et tous leurs alias. */
static bool used(const st_config *cfg, const entry *e)
{
    for (size_t i = 0; i < cfg->n_pipelines; i++) {
        const st_pipeline *p = &cfg->pipelines[i];
        for (size_t j = 0; j < p->n_inputs + p->n_outputs; j++) {
            const char *dev = j < p->n_inputs ? (p->inputs[j].kind == ST_IN_SERIAL ? p->inputs[j].device : nullptr)
                                              : (p->outputs[j - p->n_inputs].kind == ST_OUT_SERIAL
                                                     ? p->outputs[j - p->n_inputs].device
                                                     : nullptr);
            struct stat st;
            if (dev && (!strcmp(e->path, dev) || !strcmp(e->target, dev) ||
                        (!stat(dev, &st) && S_ISCHR(st.st_mode) && e->device == st.st_rdev))) return true;
        }
    }
    return false;
}

static bool same_device(const char *a, const char *b)
{
    ge_ds x = {0}, y = {0};
    st_hotplug_device_key(&x, a);
    st_hotplug_device_key(&y, b);
    bool same = !x.oom && !y.oom && x.len && x.len == y.len && !memcmp(x.s, y.s, x.len);
    ge_ds_free(&x);
    ge_ds_free(&y);
    return same;
}

static bool already_running(st_hotplug *h, const entry *e)
{
    for (size_t i = 0; i < h->n_ents; i++) {
        const entry *other = &h->ents[i];
        if (other != e && used(&h->cfg, other) && same_device(e->label, other->label)) return true;
    }
    return false;
}

/* Une liaison peut être créée pendant l'écoute. Toute nouvelle ouverture
 * doit encore être autorisée par la configuration présente sur disque. */
static bool open_allowed(st_hotplug *h, const entry *e)
{
    if (st_write_permit_taken() || !st_serial_current(e)) return false;
    st_config cfg;
    ge_ds err = {0};
    bool ok = st_config_load(h->config_path, &cfg, &err) == 0;
    ge_ds_free(&err);
    if (!ok) return false;
    bool available = h->initial == new_station(&cfg) && !used(&cfg, e);
    st_config_free(&cfg);
    return available;
}

static void next_entry(st_hotplug *h);
static void select_receiver(st_hotplug *h);

static void scan(st_hotplug *h)
{
    ents_free(h);
    ge_ds err = {0};
    h->has_cfg = st_config_load(h->config_path, &h->cfg, &err) == 0;
    ge_ds_free(&err);
    h->initial = h->has_cfg && new_station(&h->cfg);
    if (!h->has_cfg || !st_serial_collect(h->initial, &h->ents, &h->n_ents)) {
        arm(h, 3, SCAN_EVERY_MS);
        return;
    }
    /* Même nom après débranchement : le résultat ne vaut que pour le
     * périphérique qui a réellement été écouté. */
    for (size_t i = 0; i < h->n_det;) {
        detected *d = &h->det[i];
        bool here = false;
        for (size_t k = 0; k < h->n_ents && !here; k++) {
            const entry *e = &h->ents[k];
            here = d->initial == h->initial && !strcmp(e->path, d->path) && d->device == e->device &&
                   d->fs == e->fs && d->ino == e->ino && !used(&h->cfg, e);
        }
        if (here)
            i++;
        else
            det_remove(h, d->path);
    }
    h->cur = 0;
    next_entry(h);
}

static void next_entry(st_hotplug *h)
{
    for (; h->cur < h->n_ents; h->cur++) {
        entry *e = &h->ents[h->cur];
        if (used(&h->cfg, e)) continue;
        detected *last = det_find(h, e->path);
        if (last && (!h->initial || last->observations || last->retry_at > st_mono_ms())) continue;
        char at[32];
        now_utc(at);
        h->d = (detected){.path = st_strdup(e->path), .label = st_strdup(e->label), .at_utc = st_strdup(at),
                          .state = "probing", .initial = h->initial, .device = e->device, .fs = e->fs, .ino = e->ino,
                          .model = dupn(st_hotplug_model_hint(e->label)),
                          .message = st_strdup("écoute en cours (rien n'est envoyé au périphérique)")};
        if (!h->d.path || !h->d.label || !h->d.at_utc) {
            det_free(&h->d);
            h->d = (detected){0};
            break;
        }
        if (!h->initial && already_running(h, e)) {
            h->d.state = "same_device";
            free(h->d.message);
            h->d.message = st_strdup("autre port d'un récepteur déjà en service");
            det_set(h, &h->d);
            det_free(&h->d);
            h->d = (detected){0};
            continue;
        }
        if (!last) {
            det_set(h, &h->d);
            fprintf(stderr, "INFO [branchement] nouveau périphérique %s : écoute\n", e->label);
        }
        /* Une nouvelle Station essaie également les autres vitesses sur
         * ttyACM. Seuls les USB natifs identifiés se passent de ce balayage. */
        bool native = h->initial ? st_hotplug_native_label(e->label) : st_hotplug_native_usb(e->label, e->target);
        memcpy(h->bauds, BAUDS, sizeof BAUDS);
        h->n_bauds = native ? 1 : 7;
        h->baud_i = 0;
        h->last = (st_sniff){0};
        arm(h, 1, SETTLE_MS);
        return;
    }
    if (h->initial && h->cur == h->n_ents) select_receiver(h);
    ents_free(h);
    if (h->step != 4) arm(h, 3, SCAN_EVERY_MS);
}

static void close_port(st_hotplug *h)
{
    if (h->rd) {
        event_free(h->rd);
        h->rd = nullptr;
    }
    if (h->fd >= 0) {
        /* Sur un pseudo-terminal, l'autre extrémité encore ouverte peut
         * conserver TIOCEXCL. La libérer avant de rendre le verrou. */
        if (h->restore_terminal) {
            (void)tcsetattr(h->fd, TCSANOW, &h->original);
            h->restore_terminal = false;
        }
        (void)ioctl(h->fd, TIOCNXCL);
        close(h->fd);
        h->fd = -1;
    }
    free(h->buf);
    h->buf = nullptr;
    h->blen = 0;
}

static void finish_entry(st_hotplug *h)
{
    close_port(h);
    detected *d = &h->d, *old = det_find(h, d->path);
    if (h->initial && !d->observations) d->retry_at = st_mono_ms() + RETRY_MS;
    if (d->message && (!old || strcmp(old->state, d->state) || !old->message || strcmp(old->message, d->message)))
        fprintf(stderr, "INFO [branchement] %s : %s\n", d->label, d->message);
    det_set(h, d);
    det_free(d);
    *d = (detected){0};
    h->cur++;
    next_entry(h);
}

static void probe_error(st_hotplug *h, const char *what, int e)
{
    h->d.state = "error";
    h->d.reason = (e == EBUSY || e == EWOULDBLOCK) ? "busy" : (e == EACCES || e == EPERM) ? "denied" : "nothing";
    free(h->d.message);
    ge_ds m = {0};
    st_ds_printf(&m, "%s de %s : %s", what, h->d.path, strerror(e));
    h->d.message = st_ds_take(&m);
    finish_entry(h);
}

static void result(st_hotplug *h, bool has_baud)
{
    detected *d = &h->d;
    d->format = st_hotplug_classify(&h->last, &d->observations);
    d->has_baud = has_baud || h->n_bauds == 1;
    d->baud = has_baud ? h->bauds[h->baud_i] : d->has_baud ? h->bauds[0] : 0;
    free(d->message);
    ge_ds m = {0};
    if (!d->observations) {
        d->state = d->format ? "to_configure" : "not_gnss";
        d->reason = d->format ? "no_observations" : "nothing";
        if (d->format && !strcmp(d->format, "nmea")) {
            d->reason = "nmea_only";
            ge_ds_cat(&m, "récepteur GNSS qui n'émet que du NMEA : Système › Récepteur, « Configurer mon récepteur » "
                          "(sortie RTCM ou brute)");
        } else if (d->format)
            st_ds_printf(&m, "récepteur GNSS (%s) sans observations : Système › Récepteur, « Configurer mon récepteur »",
                         d->format);
        else
            ge_ds_cat(&m, "aucune donnée GNSS reconnue (autre appareil, ou récepteur muet à configurer)");
    } else {
        d->state = "to_configure";
        if (h->initial) {
            d->chain = st_strdup("base");
            ge_ds_cat(&m, "récepteur détecté");
        } else {
            ge_ds id = {0};
            char **ids = calloc(h->cfg.n_pipelines + 1, sizeof *ids);
            for (size_t i = 0; ids && i < h->cfg.n_pipelines; i++) ids[i] = h->cfg.pipelines[i].id;
            st_hotplug_chain_id(&id, d->label, ids, ids ? h->cfg.n_pipelines : 0);
            free(ids);
            d->chain = st_ds_take(&id);
            st_ds_printf(&m, "récepteur GNSS (%s) détecté ; ajout automatique désactivé : Réglages, « Ajouter un récepteur »",
                         d->format ? d->format : "?");
        }
    }
    d->message = st_ds_take(&m);
    finish_entry(h);
}

static int hex_digit(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Deux phrases distinctes dans le flux, pas deux lectures de la même
 * phrase. L'analyse générale st_sniff_buf reste celle de l'oracle. */
static size_t compter_nmea(const uint8_t *b, size_t n)
{
    size_t count = 0;
    for (size_t i = 0; i < n; ++i) {
        if (b[i] != '$') continue;
        size_t j = i + 1;
        uint8_t sum = 0;
        while (j < n && b[j] >= 32 && b[j] <= 126 && b[j] != '*' && b[j] != '$') sum ^= b[j++];
        if (j >= i + 6 && j + 2 < n && b[j] == '*' &&
            hex_digit(b[j+1]) == (sum >> 4) && hex_digit(b[j+2]) == (sum & 15) &&
            (j+3 == n || b[j+3] == '\r' || b[j+3] == '\n')) count++;
        i = j - 1;
    }
    return count;
}

size_t st_hotplug_valid_nmea(const uint8_t *b, size_t n)
{
    size_t count = compter_nmea(b, n);
    return count < 2 ? 0 : count;
}

static void probe_baud(st_hotplug *h);

/* Le premier délai vaut pour toutes les vitesses. Sur une Station neuve
 * une trame déjà reconnue justifie de laisser venir les observations lentes,
 * en gardant la même ouverture et une échéance absolue de 35 s. */
static void classify(st_hotplug *h, bool eof)
{
    event_del(h->timer);
    st_sniff s;
    if (!st_sniff_buf(h->buf, h->blen, &s)) {
        probe_error(h, "lecture", ENOMEM);
        return;
    }
    /* Une seule phrase correcte suffit pour garder ce débit, même s'il
     * en faut deux pour déclarer le format. Ne balayer après du bruit que
     * sur une Station neuve et après le contrôle des lecteurs de probe_baud. */
    size_t phrases = h->initial ? compter_nmea(h->buf, h->blen) : 0;
    if (h->initial) s.nmea_sentences = phrases >= 2 ? phrases : 0;
    bool balayer = !h->blen || (h->initial && h->blen >= 8 && !phrases);
    bool usable;
    const char *format = st_hotplug_classify(&s, &usable);
    if (format || !h->extended) h->last = s;
    if (h->initial && !eof && !usable && (format || h->extended) && h->blen < MAX_BYTES) {
        int64_t remain = h->started + OBSERVATIONS_MS - st_mono_ms();
        if (remain > 0) {
            h->extended = true;
            h->threshold = h->blen + CLASSIFY_BYTES;
            if (h->threshold > MAX_BYTES) h->threshold = MAX_BYTES;
            arm(h, 2, (unsigned)remain);
            return;
        }
    }
    if (format || h->extended) {
        result(h, true);
    } else if (!eof && balayer && ++h->baud_i < h->n_bauds) {
        probe_baud(h);
    } else {
        result(h, false);
    }
}

static void on_read(evutil_socket_t fd, short what, void *arg)
{
    (void)what;
    st_hotplug *h = arg;
    size_t left = h->threshold - h->blen;
    ssize_t n = read(fd, h->buf + h->blen, left < 4096 ? left : 4096);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n < 0) {
        int e = errno;
        event_del(h->timer);
        probe_error(h, "lecture", e);
        return;
    }
    h->blen += (size_t)n;
    if (!n || h->blen >= h->threshold) classify(h, !n);
}

/* ---- holders ----------------------------------------------------------------------------- */
/* Un inventaire incomplet n'est jamais une preuve de disponibilité. */
static bool holders(const char *device, ge_ds *who)
{
    char target[PATH_MAX];
    if (!realpath(device, target)) return false;
    DIR *d = opendir("/proc");
    if (!d) return false;
    bool complete = true, init_seen = false;
    pid_t me = getpid();
    struct dirent *de;
    size_t count = 0;
    while ((errno = 0, de = readdir(d))) {
        char *end;
        errno = 0;
        unsigned long pid = strtoul(de->d_name, &end, 10);
        if (!de->d_name[0] || *end || errno || pid > UINT32_MAX || de->d_name[0] == '+' || de->d_name[0] == '-' ||
            (de->d_name[0] == '0' && de->d_name[1]))
            continue;
        if (pid == 1) init_seen = true;
        if ((pid_t)pid == me) continue;
        char fdp[64];
        snprintf(fdp, sizeof fdp, "/proc/%lu/fd", pid);
        DIR *fds = opendir(fdp);
        if (!fds) {
            if (errno != ENOENT) complete = false;
            continue;
        }
        bool held = false;
        struct dirent *fe;
        while (!held && (errno = 0, fe = readdir(fds))) {
            if (fe->d_name[0] == '.') continue;
            char lp[128], l[PATH_MAX + 1];
            if (snprintf(lp, sizeof lp, "%s/%s", fdp, fe->d_name) >= (int)sizeof lp) {
                complete = false;
                continue;
            }
            ssize_t k = readlink(lp, l, PATH_MAX);
            if (k < 0) {
                if (errno != ENOENT) complete = false;
                continue;
            }
            l[k] = 0;
            held = !strcmp(l, target);
        }
        if (!held && errno) complete = false;
        closedir(fds);
        if (!held) continue;
        char cp[64];
        snprintf(cp, sizeof cp, "/proc/%lu/comm", pid);
        ge_ds name = {0};
        FILE *f = fopen(cp, "r");
        if (f) {
            char tmp[256];
            size_t k = fread(tmp, 1, sizeof tmp, f);
            fclose(f);
            if (ge_utf8_valid(tmp, k)) {
                ge_sv t = ge_sv_trim(ge_sv_of(tmp, k));
                ge_ds_catn(&name, t.p, t.n);
            }
        }
        if (count++) ge_ds_cat(who, ", ");
        st_ds_printf(who, "%.*s (%lu)", (int)name.len, name.s ? name.s : "", pid);
        ge_ds_free(&name);
    }
    if (errno) complete = false;
    closedir(d);
    return complete && init_seen;
}

void st_rx_holders(const char *device, ge_ds *who)
{
    (void)holders(device, who);
}

static bool reader_active(const char *device, bool *certain)
{
    ge_ds readers = {0};
    if (!holders(device, &readers)) *certain = false;
    bool busy = readers.oom || readers.len;
    ge_ds_free(&readers);
    return busy;
}

static int open_port(const entry *e, bool *certain)
{
    if (reader_active(e->target, certain)) return -EBUSY;
    int fd = open(e->target, O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) || !S_ISCHR(st.st_mode) || st.st_dev != e->fs || st.st_ino != e->ino || st.st_rdev != e->device) {
        close(fd);
        return -ENODEV;
    }
    /* L'ordre compte. Même TIOCEXCL n'est pas permis si le propriétaire
     * du terminal détient déjà le verrou. */
    if (reader_active(e->target, certain)) {
        close(fd);
        return -EBUSY;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) || ioctl(fd, TIOCEXCL)) {
        int error = errno;
        close(fd);
        return -error;
    }
    return fd;
}

int st_serial_listen_baud(int fd, uint32_t baud)
{
    speed_t sp = 0;
    switch (baud) {
    case 0: break; /* Écoute au débit en place. */
    case 9600: sp = B9600; break;
    case 19200: sp = B19200; break;
    case 38400: sp = B38400; break;
    case 57600: sp = B57600; break;
    case 115200: sp = B115200; break;
    case 230400: sp = B230400; break;
    case 460800: sp = B460800; break;
    case 921600: sp = B921600; break;
    default: return EINVAL;
    }
    struct termios t;
    if (tcgetattr(fd, &t)) return errno;
    t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF | IXANY);
    t.c_oflag &= ~(tcflag_t)OPOST;
    t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= ~(tcflag_t)(CSIZE | PARENB | CSTOPB | HUPCL);
    t.c_cflag |= CS8 | CLOCAL | CREAD;
    if (baud && (cfsetispeed(&t, sp) || cfsetospeed(&t, sp))) return errno;
    if (tcsetattr(fd, TCSANOW, &t)) return errno;
    return 0;
}

static void probe_baud(st_hotplug *h)
{
    if (h->fd < 0) {
        const entry *e = &h->ents[h->cur];
        if (!open_allowed(h, e)) {
            detected *old = det_find(h, e->path);
            if (old && !strcmp(old->state, "probing")) det_remove(h, e->path);
            det_free(&h->d);
            h->d = (detected){0};
            ents_free(h);
            arm(h, 3, SCAN_EVERY_MS);
            return;
        }
        bool certain = true;
        int fd = open_port(e, &certain);
        if (fd < 0) {
            probe_error(h, "ouverture", -fd);
            return;
        }
        h->fd = fd;
        if (tcgetattr(fd, &h->original)) {
            probe_error(h, "lecture", errno);
            return;
        }
        h->restore_terminal = true;
        /* Écouter d'abord au débit en place, y compris après restauration.
         * Sur USB natif, 115200 est seulement le débit logique de la chaîne. */
        static const speed_t speeds[] = {B115200, B460800, B921600, B230400, B38400, B57600, B9600};
        speed_t original = cfgetospeed(&h->original);
        if (h->n_bauds > 1) {
            size_t i = 0;
            while (i < h->n_bauds && original != speeds[i]) i++;
            if (i < h->n_bauds || original == B19200) {
                memmove(h->bauds + 1, h->bauds, i * sizeof *h->bauds);
                h->bauds[0] = original == B19200 ? 19200 : BAUDS[i];
                if (original == B19200) h->n_bauds++;
            } else {
                /* Débit non représentable : ne pas inventer une vitesse. */
                probe_error(h, "écoute", EINVAL);
                return;
            }
            if (!certain) h->n_bauds = 1;
        }
        h->buf = malloc(h->initial ? MAX_BYTES : CLASSIFY_BYTES);
        h->rd = event_new(h->base, fd, EV_READ | EV_PERSIST, on_read, h);
        if (!h->buf || !h->rd || event_add(h->rd, nullptr)) {
            probe_error(h, "lecture", ENOMEM);
            return;
        }
    }
    if (h->baud_i) {
        bool certain = true;
        if (reader_active(h->ents[h->cur].target, &certain) || !certain) {
            probe_error(h, "écoute", EBUSY);
            return;
        }
        /* Le délai et la réception peuvent tomber dans le même tour de la
         * boucle. Ne jamais purger les premiers octets pour changer de débit. */
        int waiting;
        if (ioctl(h->fd, FIONREAD, &waiting)) {
            probe_error(h, "lecture", errno);
            return;
        }
        /* Des octets déjà jugés illisibles à ce débit ne sont pas des premiers octets. */
        if (waiting && !h->blen) {
            h->baud_i--;
            arm(h, 2, LISTEN_MS);
            return;
        }
    }
    int err = st_serial_listen_baud(h->fd, h->baud_i ? h->bauds[h->baud_i] : 0);
    if (err) {
        probe_error(h, "réglage", err);
        return;
    }
    /* Le reste du bruit de la vitesse précédente ne doit pas compter pour celle-ci. */
    if (h->baud_i && h->blen && tcflush(h->fd, TCIFLUSH)) {
        probe_error(h, "lecture", errno);
        return;
    }
    h->threshold = CLASSIFY_BYTES;
    h->blen = 0;
    h->extended = false;
    h->started = st_mono_ms();
    arm(h, 2, LISTEN_MS);
}

/* Pendant les écoutes successives un périphérique peut disparaître ou
 * un autre se présenter. Dans ce cas, le prochain passage tranche. */
static bool unchanged_ports(const st_hotplug *h)
{
    entry *ports;
    size_t n;
    if (!st_serial_collect(true, &ports, &n)) return false;
    bool same = n == h->n_ents;
    for (size_t i = 0; i < n && same; i++) {
        const entry *a = &h->ents[i], *b = &ports[i];
        same = !strcmp(a->path, b->path) && a->device == b->device && a->ino == b->ino && a->fs == b->fs;
    }
    st_serial_entries_free(ports, n);
    return same;
}

static void select_receiver(st_hotplug *h)
{
    detected *first = nullptr;
    bool several = false;
    for (size_t i = 0; i < h->n_ents; i++) {
        detected *d = det_find(h, h->ents[i].path);
        if (!d || !strcmp(d->state, "probing")) return;
        if (!d->observations) continue;
        if (!first)
            first = d;
        else if (!st_hotplug_native_label(first->label) || !st_hotplug_native_label(d->label) || !same_device(first->label, d->label))
            several = true;
    }
    if (!first) return;
    for (size_t i = 0; i < h->n_det; i++)
        if (h->det[i].observations) h->det[i].reason = several ? "several" : nullptr;
    if (several || !st_write_permit_acquire()) return;

    /* Ne pas décider sur la copie du début de passage. Une restauration
     * ou un ajout manuel a pu être enregistré entre-temps. */
    st_config fresh;
    ge_ds err = {0}, backup = {0}, what = {0};
    bool loaded = st_config_load(h->config_path, &fresh, &err) == 0;
    bool add = loaded && new_station(&fresh) && unchanged_ports(h);
    if (loaded) st_config_free(&fresh);
    if (!add) {
        st_write_permit_release();
        ge_ds_free(&err);
        return;
    }

    sj *c = sj_obj(), *in = sj_obj();
    bool ok = c && in && sj_set(in, "kind", sj_str("serial")) && sj_set(in, "device", sj_str(first->path)) &&
              sj_set(in, "baud", sj_u64(first->baud)) && sj_set(c, "op", sj_str("receiver_add")) &&
              sj_set(c, "id", sj_str("base")) && sj_set(c, "rinex", sj_bool(true));
    if (ok) ok = sj_set(c, "input", in);
    else sj_free(in);
    st_change ch;
    int r = -2;
    if (ok && st_change_from_json(c, &ch)) {
        r = st_settings_rewrite(h->config_path, h->mode, &ch, &backup, &what, &err);
        st_change_free(&ch);
    }
    sj_free(c);
    ge_ds msg = {0};
    if (r == 0) {
        const char *slash = strrchr(h->config_path, '/');
        char *base = slash ? st_strndup(h->config_path, (size_t)(slash - h->config_path)) : st_strdup(".");
        st_ds_printf(&msg, "premier récepteur détecté (%s, %u bauds) : %s",
                     first->format ? first->format : "?", (unsigned)first->baud, what.s ? what.s : "");
        st_settings_journal_at(base ? base : ".", msg.s ? msg.s : "", backup.s ? backup.s : "", -1);
        free(base);
        fprintf(stderr, "WARN [branchement] %s ; relance de la station\n", msg.s ? msg.s : "");
        st_hub_report("warning", "station_core::hotplug", msg.s ? msg.s : "");
        st_notify_publish("receiver_added", "hotplug:base", "info",
                          "premier récepteur branché, chaîne « base » ajoutée ; la station redémarre");
        first->state = "added";
        free(first->message);
        first->message = st_ds_take(&msg);
        /* La garde d'écriture reste prise jusqu'à la relance. */
        arm(h, 4, 2000);
    } else {
        st_write_permit_release();
        st_ds_printf(&msg, "ajout refusé : %s", err.s ? err.s : "mémoire épuisée");
        if (!first->message || !msg.s || strcmp(first->message, msg.s))
            fprintf(stderr, "WARN [branchement] %s : %s\n", first->label, msg.s ? msg.s : "");
        free(first->message);
        first->message = st_ds_take(&msg);
        first->state = "error";
        first->observations = false;
        first->retry_at = st_mono_ms() + RETRY_MS;
    }
    ge_ds_free(&msg);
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
    case 2: classify(h, false); break;
    case 4: h->restart(h->arg); break;
    default: scan(h); break;
    }
}

st_hotplug *st_hotplug_start(struct event_base *base, const char *config_path, st_mode mode,
                             void (*restart)(void *), void *arg)
{
    st_hotplug *h = calloc(1, sizeof *h);
    if (!h) return nullptr;
    *h = (st_hotplug){.base = base, .mode = mode, .restart = restart, .arg = arg, .fd = -1};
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
    close_port(h);
    ents_free(h);
    det_free(&h->d);
    for (size_t i = 0; i < h->n_det; i++) det_free(&h->det[i]);
    free(h->det);
    free(h->config_path);
    free(h);
}
