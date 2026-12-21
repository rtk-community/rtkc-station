/* Réseau simulé : port de crates/gnss-engine/src/simnet.rs (lot 2d), avec l'écriture JSON de
 * serde_json (zmij, itoa, échappements) et sa relecture (grammaire, nombres et règles des
 * dérivations serde : struct en objet ou en tableau, champs inconnus ignorés, doublons et
 * absences refusés, `Option` absente = None). */
#include "gnss_engine/ge_simnet.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ge_rsx.h"
#include "ge_json.h"
#include "ge_text.h"
#include "gnss_codec/gc_rs.h"
#include "gnss_engine/ge_models.h"

static bool str_dup(ge_string *dst, const char *p, size_t n)
{
    dst->s = malloc(n + 1);
    dst->len = 0;
    if (!dst->s) return false;
    if (n) memcpy(dst->s, p, n);
    dst->s[n] = 0;
    dst->len = n;
    return true;
}

static bool str_eq(const ge_string *s, const char *p, size_t n)
{
    return s->len == n && (n == 0 || memcmp(s->s, p, n) == 0);
}

/* ---- Récepteurs et configuration -------------------------------------------------------- */
int ge_net_receiver_base(const char *name, size_t n, ge_geodetic marker, ge_net_receiver *out)
{
    if ((!name && n) || !out) return GC_ERR_NULL;
    *out = (ge_net_receiver){.role = GE_ROLE_BASE, .marker = marker, .motion = {.kind = GE_MOTION_STATIC}};
    return str_dup(&out->name, name ? name : "", n) ? GC_OK : GC_ERR_NOMEM;
}

int ge_net_receiver_rover(const char *name, size_t n, ge_geodetic marker, ge_motion motion, ge_net_receiver *out)
{
    int rc = ge_net_receiver_base(name, n, marker, out);
    if (rc == GC_OK) {
        out->role = GE_ROLE_ROVER;
        out->motion = motion;
    }
    return rc;
}

void ge_net_receiver_free(ge_net_receiver *r)
{
    if (r) ge_string_free(&r->name);
}

void ge_simnet_config_new(ge_simnet_config *c, ge_geodetic center, const ge_sim_config *world)
{
    c->world = *world;
    c->atmosphere = ge_atmosphere_new(center, world->start);
    c->receivers = nullptr;
    c->n_receivers = 0;
}

uint64_t ge_simnet_receiver_seed(const ge_simnet_config *c, size_t k)
{
    if (k < c->n_receivers && c->receivers[k].receiver_seed != 0) return c->receivers[k].receiver_seed;
    return (uint64_t)k + 1;
}

int ge_simnet_receiver_config(const ge_simnet_config *c, size_t k, ge_sim_config *out)
{
    if (!c || !out) return GC_ERR_NULL;
    if (k >= c->n_receivers) return GC_NONE;
    const ge_net_receiver *r = &c->receivers[k];
    uint64_t seed = ge_simnet_receiver_seed(c, k);
    *out = c->world;
    out->marker = r->marker;
    out->motion = r->motion;
    out->arp_offset_enu[0] = 0.0;
    out->arp_offset_enu[1] = 0.0;
    out->arp_offset_enu[2] = r->arp_h;
    out->receiver_seed = seed;
    out->clk_rcv_s = r->has_clock_s ? r->clock_s : c->world.clk_rcv_s + 1.0e-5 * (double)(seed % 64);
    out->has_atmosphere = true;
    out->atmosphere = c->atmosphere;
    return GC_OK;
}

void ge_simnet_plane_km(const ge_simnet_config *c, const ge_net_receiver *r, double *east, double *north)
{
    ge_atmosphere_plane_km(&c->atmosphere, r->marker.lat, r->marker.lon, east, north);
}

/* ---- Simulation ----------------------------------------------------------------------------- */
void ge_network_run_free(ge_network_run *r)
{
    if (!r) return;
    ge_nav_store_free(&r->nav);
    for (size_t i = 0; i < r->n_receivers; i++) {
        ge_receiver_run *x = &r->receivers[i];
        ge_net_receiver_free(&x->receiver);
        for (size_t k = 0; k < x->n; k++) {
            ge_epoch_obs_free(&x->obs[k]);
            ge_epoch_truth_free(&x->truth[k]);
        }
        free(x->obs);
        free(x->truth);
    }
    free(r->receivers);
    r->receivers = nullptr;
    r->n_receivers = 0;
}

int ge_simnet_simulate(const ge_simnet_config *c, ge_network_run *out)
{
    if (!c || !out || (!c->receivers && c->n_receivers)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    ge_nav_store_new(&out->nav);
    if (c->n_receivers) {
        out->receivers = calloc(c->n_receivers, sizeof *out->receivers);
        if (!out->receivers) return GC_ERR_NOMEM;
    }
    for (size_t k = 0; k < c->n_receivers; k++) {
        ge_sim_config wc;
        int rc = ge_simnet_receiver_config(c, k, &wc);
        if (rc != GC_OK) {
            ge_network_run_free(out);
            return rc;
        }
        ge_sim_world w;
        rc = ge_sim_world_new(&w, &wc);
        if (rc != GC_OK) {
            ge_network_run_free(out);
            return rc;
        }
        ge_receiver_run *x = &out->receivers[out->n_receivers];
        rc = ge_sim_generate(&w, &x->obs, &x->truth, &x->n);
        if (rc != GC_OK) {
            ge_sim_world_free(&w);
            ge_network_run_free(out);
            return rc;
        }
        if (k == 0) {
            /* `nav = w.nav.clone()` : le monde est libéré juste après, on prend son magasin */
            ge_nav_store_free(&out->nav);
            out->nav = w.nav;
            ge_nav_store_new(&w.nav);
        }
        ge_sim_world_free(&w);
        const ge_net_receiver *r = &c->receivers[k];
        x->receiver = *r;
        if (!str_dup(&x->receiver.name, r->name.s ? r->name.s : "", r->name.len)) {
            x->receiver.name = (ge_string){0};
            out->n_receivers++;
            ge_network_run_free(out);
            return GC_ERR_NOMEM;
        }
        x->receiver_seed = ge_simnet_receiver_seed(c, k);
        out->n_receivers++;
    }
    return GC_OK;
}

const ge_receiver_run *ge_network_run_receiver(const ge_network_run *r, const char *name, size_t n)
{
    if (!r || (!name && n)) return nullptr;
    for (size_t i = 0; i < r->n_receivers; i++)
        if (str_eq(&r->receivers[i].receiver.name, name, n)) return &r->receivers[i];
    return nullptr;
}

/* ---- Dispositions --------------------------------------------------------------------------- */
int ge_simnet_triangle(double side_km, double **out, size_t *n)
{
    if (!out || !n) return GC_ERR_NULL;
    double *v = malloc(6 * sizeof *v);
    if (!v) return GC_ERR_NOMEM;
    double r = side_km / sqrt(3.0);
    for (int k = 0; k < 3; k++) {
        double a = GE_TAU * (double)k / 3.0;
        v[2 * k] = r * sin(a);
        v[2 * k + 1] = r * cos(a);
    }
    *out = v;
    *n = 3;
    return GC_OK;
}

int ge_simnet_grid(size_t nx, size_t ny, double spacing_km, double **out, size_t *n)
{
    if (!out || !n) return GC_ERR_NULL;
    size_t cnt, sz;
    if (ckd_mul(&cnt, nx, ny) || ckd_mul(&sz, cnt, 2 * sizeof(double))) return GC_ERR_NOMEM;
    double *v = malloc(sz ? sz : 1);
    if (!v) return GC_ERR_NOMEM;
    size_t k = 0;
    for (size_t j = 0; j < ny; j++)
        for (size_t i = 0; i < nx; i++) {
            v[2 * k] = ((double)i - ((double)nx - 1.0) / 2.0) * spacing_km;
            v[2 * k + 1] = ((double)j - ((double)ny - 1.0) / 2.0) * spacing_km;
            k++;
        }
    *out = v;
    *n = cnt;
    return GC_OK;
}

int ge_simnet_sparse(size_t nx, size_t ny, double spacing_km, uint64_t seed, double **out, size_t *n)
{
    double *v;
    size_t m;
    int rc = ge_simnet_grid(nx, ny, spacing_km, &v, &m);
    if (rc != GC_OK) return rc;
    cp_stdrng rng;
    cp_stdrng_seed_from_u64(&rng, seed ^ UINT64_C(0x5EED5A7E11E5));
    for (size_t k = 0; k < m; k++) {
        double a, b;
        if (cp_rng_range_incl_f64(&rng, -0.25, 0.25, &a) != GC_OK || cp_rng_range_incl_f64(&rng, -0.25, 0.25, &b) != GC_OK) {
            free(v);
            return GC_ERR_ARG;
        }
        v[2 * k] = v[2 * k] + spacing_km * a;
        v[2 * k + 1] = v[2 * k + 1] + spacing_km * b;
    }
    size_t holes = m / 5;
    if (holes < 1) holes = 1;
    size_t cap = m >= 3 ? m - 3 : 0;
    if (holes > cap) holes = cap;
    for (size_t h = 0; h < holes; h++) {
        uint64_t k;
        if (cp_rng_range_u64(&rng, 0, m, &k) != GC_OK) {
            free(v);
            return GC_ERR_ARG;
        }
        memmove(v + 2 * k, v + 2 * (k + 1), (m - k - 1) * 2 * sizeof *v);
        m--;
    }
    *out = v;
    *n = m;
    return GC_OK;
}

double ge_simnet_distance_km(const ge_geodetic *a, const ge_geodetic *b)
{
    double pa[3], pb[3], d[3];
    ge_geodetic_to_ecef(*a, pa);
    ge_geodetic_to_ecef(*b, pb);
    ge_sub(pa, pb, d);
    return ge_norm(d) / 1000.0;
}

int ge_simnet_plane_weights(const double a[2], const double b[2], const double c[2], const double p[2], double w[3])
{
    if (!a || !b || !c || !p || !w) return GC_ERR_NULL;
    double ux = b[0] - a[0], uy = b[1] - a[1];
    double vx = c[0] - a[0], vy = c[1] - a[1];
    double det = ux * vy - uy * vx;
    double scale = sqrt(ux * ux + uy * uy) * sqrt(vx * vx + vy * vy);
    if (scale == 0.0 || fabs(det) < 1e-12 * scale) return GC_NONE;
    double px = p[0] - a[0], py = p[1] - a[1];
    double wb = (px * vy - py * vx) / det;
    double wc = (ux * py - uy * px) / det;
    w[0] = 1.0 - wb - wc;
    w[1] = wb;
    w[2] = wc;
    return GC_OK;
}

/* ---- Vérité ----------------------------------------------------------------------------------- */
double ge_sat_record_iono_m(const ge_sat_record *s, double f_hz) { return ge_iono_delay_m(s->stec_tecu, f_hz); }

const ge_sat_record *ge_epoch_record_sat(const ge_epoch_record *e, const char *id, size_t n)
{
    if (!e || (!id && n)) return nullptr;
    for (size_t i = 0; i < e->n_sats; i++)
        if (str_eq(&e->sats[i].sat, id, n)) return &e->sats[i];
    return nullptr;
}

int ge_receiver_truth_plane_km(const ge_receiver_truth *r, const ge_atmosphere *a, size_t k, double *east, double *north)
{
    if (!r || !a || !east || !north) return GC_ERR_NULL;
    if (k >= r->n_epochs) return GC_NONE;
    ge_geodetic g = ge_geodetic_from_ecef(r->epochs[k].ecef);
    ge_atmosphere_plane_km(a, g.lat, g.lon, east, north);
    return GC_OK;
}

const ge_receiver_truth *ge_network_truth_receiver(const ge_network_truth *t, const char *name, size_t n)
{
    if (!t || (!name && n)) return nullptr;
    for (size_t i = 0; i < t->n_receivers; i++)
        if (str_eq(&t->receivers[i].name, name, n)) return &t->receivers[i];
    return nullptr;
}

static void sat_record_free(ge_sat_record *s)
{
    ge_string_free(&s->sat);
    for (size_t i = 0; i < s->n_amb; i++) ge_string_free(&s->amb[i].sig);
    free(s->amb);
    s->amb = nullptr;
    s->n_amb = 0;
}

static void epoch_record_free(ge_epoch_record *e)
{
    for (size_t i = 0; i < e->n_sats; i++) sat_record_free(&e->sats[i]);
    free(e->sats);
    e->sats = nullptr;
    e->n_sats = 0;
}

static void receiver_truth_free(ge_receiver_truth *r)
{
    ge_string_free(&r->name);
    ge_string_free(&r->obs);
    for (size_t i = 0; i < r->n_epochs; i++) epoch_record_free(&r->epochs[i]);
    free(r->epochs);
    r->epochs = nullptr;
    r->n_epochs = 0;
}

void ge_network_truth_free(ge_network_truth *t)
{
    if (!t) return;
    ge_string_free(&t->format);
    ge_string_free(&t->start_utc);
    ge_string_free(&t->nav);
    for (size_t i = 0; i < t->n_receivers; i++) receiver_truth_free(&t->receivers[i]);
    free(t->receivers);
    t->receivers = nullptr;
    t->n_receivers = 0;
}

/* Insertion dans une table triée de clés (BTreeMap::insert : la dernière valeur gagne). */
static int amb_insert(ge_sat_record *s, size_t *cap, const char *k, size_t kn, int64_t v)
{
    size_t lo = 0, hi = s->n_amb;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const ge_string *x = &s->amb[mid].sig;
        size_t m = x->len < kn ? x->len : kn;
        int c = m ? memcmp(x->s, k, m) : 0;
        if (c == 0) c = x->len < kn ? -1 : (x->len > kn ? 1 : 0);
        if (c == 0) {
            s->amb[mid].n = v;
            return GC_OK;
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (s->n_amb == *cap) {
        size_t nc = *cap ? *cap * 2 : 4;
        ge_amb_entry *q = realloc(s->amb, nc * sizeof *q);
        if (!q) return GC_ERR_NOMEM;
        s->amb = q;
        *cap = nc;
    }
    ge_amb_entry e;
    if (!str_dup(&e.sig, k, kn)) return GC_ERR_NOMEM;
    e.n = v;
    memmove(s->amb + lo + 1, s->amb + lo, (s->n_amb - lo) * sizeof *s->amb);
    s->amb[lo] = e;
    s->n_amb++;
    return GC_OK;
}

static int epoch_record(const ge_epoch_truth *e, ge_epoch start, ge_epoch_record *out)
{
    *out = (ge_epoch_record){0};
    out->t_s = ge_epoch_diff(e->t, start);
    memcpy(out->ecef, e->pos, sizeof out->ecef);
    out->clock_s = e->clock_s;
    out->zhd_m = e->zhd;
    out->zwd_m = e->zwd;
    if (e->n_sats) {
        out->sats = calloc(e->n_sats, sizeof *out->sats);
        if (!out->sats) return GC_ERR_NOMEM;
    }
    for (size_t i = 0; i < e->n_sats; i++) {
        const ge_sat_truth *s = &e->sats[i];
        ge_sat_record *r = &out->sats[i];
        out->n_sats++;
        char b[16];
        size_t n = gc_sat_format(s->sat, b, sizeof b);
        if (!str_dup(&r->sat, b, n)) return GC_ERR_NOMEM;
        r->az_deg = ge_deg(s->az);
        r->el_deg = ge_deg(s->el);
        r->stec_tecu = s->stec;
        r->vtec_tecu = s->vtec;
        r->tropo_m = s->tropo;
        r->range_m = s->range;
        r->sat_clock_m = s->sat_clock;
        r->orbit_m = s->orbit;
        r->windup_cycles = s->windup;
        size_t cap = 0;
        for (size_t k = 0; k < s->n_ambiguities; k++) {
            n = gc_signal_format(s->ambiguities[k].sig, b, sizeof b);
            int rc = amb_insert(r, &cap, b, n, s->ambiguities[k].n);
            if (rc != GC_OK) return rc;
        }
    }
    return GC_OK;
}

int ge_network_truth_from_run(const ge_simnet_config *c, const ge_network_run *run, ge_network_truth *out)
{
    if (!c || !run || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    ge_epoch start = c->world.start;
    ge_civil u = ge_epoch_to_utc(start, nullptr);
    int64_t week;
    double tow;
    ge_epoch_to_gps(start, &week, &tow);
    ge_geodetic o = c->atmosphere.origin;
    int rc = GC_OK;
    if (!str_dup(&out->format, GE_TRUTH_FORMAT, strlen(GE_TRUTH_FORMAT))) rc = GC_ERR_NOMEM;
    ge_ds d = {0};
    ge_ds_int(&d, u.y, 4, true);
    ge_ds_ch(&d, '-');
    ge_ds_uint(&d, u.m, 2, true);
    ge_ds_ch(&d, '-');
    ge_ds_uint(&d, u.d, 2, true);
    ge_ds_ch(&d, 'T');
    ge_ds_uint(&d, u.h, 2, true);
    ge_ds_ch(&d, ':');
    ge_ds_uint(&d, u.min, 2, true);
    ge_ds_ch(&d, ':');
    char sb[400];
    size_t sn = gc_fmt_fixed(sb, sizeof sb, u.s, 3, 6, true);
    ge_ds_catn(&d, sb, sn < sizeof sb ? sn : sizeof sb - 1);
    ge_ds_ch(&d, 'Z');
    if (d.oom) rc = GC_ERR_NOMEM;
    else {
        out->start_utc.s = d.s;
        out->start_utc.len = d.len;
        d.s = nullptr;
    }
    ge_ds_free(&d);
    out->start_gps_week = week;
    out->start_gps_tow = tow;
    out->duration_s = c->world.duration_s;
    out->interval_s = c->world.interval_s;
    out->seed = c->world.seed;
    out->orbit_errors = c->world.ssr_offsets;
    out->noise_code_m = c->world.noise_code;
    out->noise_phase_m = c->world.noise_phase;
    out->center = (ge_net_center){ge_deg(o.lat), ge_deg(o.lon), o.h};
    out->plane_radius_km = 6371.0;
    out->atmosphere = c->atmosphere;
    if (rc == GC_OK && !str_dup(&out->nav, "brdc.nav", 8)) rc = GC_ERR_NOMEM;
    if (rc == GC_OK && run->n_receivers) {
        out->receivers = calloc(run->n_receivers, sizeof *out->receivers);
        if (!out->receivers) rc = GC_ERR_NOMEM;
    }
    for (size_t i = 0; rc == GC_OK && i < run->n_receivers; i++) {
        const ge_receiver_run *r = &run->receivers[i];
        ge_receiver_truth *t = &out->receivers[i];
        out->n_receivers++;
        ge_geodetic g = r->receiver.marker;
        const ge_string *nm = &r->receiver.name;
        if (!str_dup(&t->name, nm->s ? nm->s : "", nm->len)) {
            rc = GC_ERR_NOMEM;
            break;
        }
        t->role = r->receiver.role;
        ge_ds ob = {0};
        ge_ds_catn(&ob, nm->s ? nm->s : "", nm->len);
        ge_ds_cat(&ob, ".obs");
        if (ob.oom) {
            ge_ds_free(&ob);
            rc = GC_ERR_NOMEM;
            break;
        }
        t->obs.s = ob.s;
        t->obs.len = ob.len;
        t->lat_deg = ge_deg(g.lat);
        t->lon_deg = ge_deg(g.lon);
        t->h_m = g.h;
        ge_geodetic_to_ecef(g, t->ecef);
        ge_atmosphere_plane_km(&c->atmosphere, g.lat, g.lon, &t->east_km, &t->north_km);
        t->arp_h_m = r->receiver.arp_h;
        t->receiver_seed = r->receiver_seed;
        t->moving = r->receiver.motion.kind != GE_MOTION_STATIC;
        if (r->n) {
            t->epochs = calloc(r->n, sizeof *t->epochs);
            if (!t->epochs) {
                rc = GC_ERR_NOMEM;
                break;
            }
        }
        for (size_t k = 0; rc == GC_OK && k < r->n; k++) {
            t->n_epochs++;
            rc = epoch_record(&r->truth[k], start, &t->epochs[k]);
        }
    }
    if (rc != GC_OK) ge_network_truth_free(out);
    return rc;
}

/* ---- Écriture JSON (serde_json) : ge_json.h ---------------------------------------------------- */
#define js_str ge_json_str
#define js_f64 ge_json_f64
#define js_key ge_json_key
static void js_gstr(ge_ds *d, const ge_string *s) { js_str(d, s->s ? s->s : "", s->len); }

static void js_v3(ge_ds *d, const double v[3])
{
    ge_ds_ch(d, '[');
    for (int i = 0; i < 3; i++) {
        if (i) ge_ds_ch(d, ',');
        js_f64(d, v[i]);
    }
    ge_ds_ch(d, ']');
}

static void js_atmosphere(ge_ds *d, const ge_atmosphere *a)
{
    ge_ds_ch(d, '{');
    js_key(d, "origin", true);
    ge_ds_ch(d, '{');
    js_key(d, "lat", true);
    js_f64(d, a->origin.lat);
    js_key(d, "lon", false);
    js_f64(d, a->origin.lon);
    js_key(d, "h", false);
    js_f64(d, a->origin.h);
    ge_ds_ch(d, '}');
    js_key(d, "t0", false);
    ge_ds_ch(d, '{');
    js_key(d, "sec", true);
    ge_ds_int(d, a->t0.sec, 0, false);
    js_key(d, "frac", false);
    js_f64(d, a->t0.frac);
    ge_ds_ch(d, '}');
    const ge_iono_field *io = &a->iono;
    js_key(d, "iono", false);
    ge_ds_ch(d, '{');
    js_key(d, "shell_km", true);
    js_f64(d, io->shell_km);
    js_key(d, "vtec_tecu", false);
    js_f64(d, io->vtec_tecu);
    js_key(d, "grad_east", false);
    js_f64(d, io->grad_east);
    js_key(d, "grad_north", false);
    js_f64(d, io->grad_north);
    js_key(d, "drift_tecu_h", false);
    js_f64(d, io->drift_tecu_h);
    js_key(d, "bump", false);
    if (io->has_bump) {
        const ge_iono_bump *b = &io->bump;
        ge_ds_ch(d, '{');
        js_key(d, "amplitude_tecu", true);
        js_f64(d, b->amplitude_tecu);
        js_key(d, "east_km", false);
        js_f64(d, b->east_km);
        js_key(d, "north_km", false);
        js_f64(d, b->north_km);
        js_key(d, "radius_km", false);
        js_f64(d, b->radius_km);
        js_key(d, "speed_east_kmh", false);
        js_f64(d, b->speed_east_kmh);
        js_key(d, "speed_north_kmh", false);
        js_f64(d, b->speed_north_kmh);
        ge_ds_ch(d, '}');
    } else
        ge_ds_cat(d, "null");
    js_key(d, "wave", false);
    if (io->has_wave) {
        const ge_iono_wave *w = &io->wave;
        ge_ds_ch(d, '{');
        js_key(d, "amplitude_tecu", true);
        js_f64(d, w->amplitude_tecu);
        js_key(d, "wavelength_km", false);
        js_f64(d, w->wavelength_km);
        js_key(d, "period_s", false);
        js_f64(d, w->period_s);
        js_key(d, "azimuth_deg", false);
        js_f64(d, w->azimuth_deg);
        ge_ds_ch(d, '}');
    } else
        ge_ds_cat(d, "null");
    js_key(d, "rays", false);
    ge_ds_cat(d, io->rays == GE_IONO_RAYS_PARALLEL ? "\"parallel\"" : "\"shell\"");
    ge_ds_ch(d, '}');
    const ge_tropo_field *t = &a->tropo;
    js_key(d, "tropo", false);
    ge_ds_ch(d, '{');
    const char *names[11] = {"zwd_m", "grad_east", "grad_north", "zwd_amplitude", "zwd_period_s", "wet_scale_height_m",
                             "pressure_hpa", "pressure_east", "pressure_north", "gradient_north_m", "gradient_east_m"};
    const double vals[11] = {t->zwd_m, t->grad_east, t->grad_north, t->zwd_amplitude, t->zwd_period_s,
                             t->wet_scale_height_m, t->pressure_hpa, t->pressure_east, t->pressure_north,
                             t->gradient_north_m, t->gradient_east_m};
    for (int i = 0; i < 11; i++) {
        js_key(d, names[i], i == 0);
        js_f64(d, vals[i]);
    }
    ge_ds_ch(d, '}');
    ge_ds_ch(d, '}');
}

int ge_network_truth_to_json(const ge_network_truth *t, ge_string *out)
{
    if (!t || !out) return GC_ERR_NULL;
    *out = (ge_string){0};
    ge_ds d = {0};
    ge_ds_ch(&d, '{');
    js_key(&d, "format", true);
    js_gstr(&d, &t->format);
    js_key(&d, "start_utc", false);
    js_gstr(&d, &t->start_utc);
    js_key(&d, "start_gps_week", false);
    ge_ds_int(&d, t->start_gps_week, 0, false);
    js_key(&d, "start_gps_tow", false);
    js_f64(&d, t->start_gps_tow);
    js_key(&d, "duration_s", false);
    js_f64(&d, t->duration_s);
    js_key(&d, "interval_s", false);
    js_f64(&d, t->interval_s);
    js_key(&d, "seed", false);
    ge_ds_uint(&d, t->seed, 0, false);
    js_key(&d, "orbit_errors", false);
    ge_ds_cat(&d, t->orbit_errors ? "true" : "false");
    js_key(&d, "noise_code_m", false);
    js_f64(&d, t->noise_code_m);
    js_key(&d, "noise_phase_m", false);
    js_f64(&d, t->noise_phase_m);
    js_key(&d, "center", false);
    ge_ds_ch(&d, '{');
    js_key(&d, "lat_deg", true);
    js_f64(&d, t->center.lat_deg);
    js_key(&d, "lon_deg", false);
    js_f64(&d, t->center.lon_deg);
    js_key(&d, "h_m", false);
    js_f64(&d, t->center.h_m);
    ge_ds_ch(&d, '}');
    js_key(&d, "plane_radius_km", false);
    js_f64(&d, t->plane_radius_km);
    js_key(&d, "atmosphere", false);
    js_atmosphere(&d, &t->atmosphere);
    js_key(&d, "nav", false);
    js_gstr(&d, &t->nav);
    js_key(&d, "receivers", false);
    ge_ds_ch(&d, '[');
    for (size_t i = 0; i < t->n_receivers; i++) {
        const ge_receiver_truth *r = &t->receivers[i];
        if (i) ge_ds_ch(&d, ',');
        ge_ds_ch(&d, '{');
        js_key(&d, "name", true);
        js_gstr(&d, &r->name);
        js_key(&d, "role", false);
        ge_ds_cat(&d, r->role == GE_ROLE_ROVER ? "\"rover\"" : "\"base\"");
        js_key(&d, "obs", false);
        js_gstr(&d, &r->obs);
        js_key(&d, "lat_deg", false);
        js_f64(&d, r->lat_deg);
        js_key(&d, "lon_deg", false);
        js_f64(&d, r->lon_deg);
        js_key(&d, "h_m", false);
        js_f64(&d, r->h_m);
        js_key(&d, "ecef", false);
        js_v3(&d, r->ecef);
        js_key(&d, "east_km", false);
        js_f64(&d, r->east_km);
        js_key(&d, "north_km", false);
        js_f64(&d, r->north_km);
        js_key(&d, "arp_h_m", false);
        js_f64(&d, r->arp_h_m);
        js_key(&d, "receiver_seed", false);
        ge_ds_uint(&d, r->receiver_seed, 0, false);
        js_key(&d, "moving", false);
        ge_ds_cat(&d, r->moving ? "true" : "false");
        js_key(&d, "epochs", false);
        ge_ds_ch(&d, '[');
        for (size_t k = 0; k < r->n_epochs; k++) {
            const ge_epoch_record *e = &r->epochs[k];
            if (k) ge_ds_ch(&d, ',');
            ge_ds_ch(&d, '{');
            js_key(&d, "t_s", true);
            js_f64(&d, e->t_s);
            js_key(&d, "ecef", false);
            js_v3(&d, e->ecef);
            js_key(&d, "clock_s", false);
            js_f64(&d, e->clock_s);
            js_key(&d, "zhd_m", false);
            js_f64(&d, e->zhd_m);
            js_key(&d, "zwd_m", false);
            js_f64(&d, e->zwd_m);
            js_key(&d, "sats", false);
            ge_ds_ch(&d, '[');
            for (size_t q = 0; q < e->n_sats; q++) {
                const ge_sat_record *s = &e->sats[q];
                if (q) ge_ds_ch(&d, ',');
                ge_ds_ch(&d, '{');
                js_key(&d, "sat", true);
                js_gstr(&d, &s->sat);
                const char *names[9] = {"az_deg", "el_deg", "stec_tecu", "vtec_tecu", "tropo_m",
                                        "range_m", "sat_clock_m", "orbit_m", "windup_cycles"};
                const double vals[9] = {s->az_deg, s->el_deg, s->stec_tecu, s->vtec_tecu, s->tropo_m,
                                        s->range_m, s->sat_clock_m, s->orbit_m, s->windup_cycles};
                for (int z = 0; z < 9; z++) {
                    js_key(&d, names[z], false);
                    js_f64(&d, vals[z]);
                }
                js_key(&d, "amb", false);
                ge_ds_ch(&d, '{');
                for (size_t z = 0; z < s->n_amb; z++) {
                    if (z) ge_ds_ch(&d, ',');
                    js_gstr(&d, &s->amb[z].sig);
                    ge_ds_ch(&d, ':');
                    ge_ds_int(&d, s->amb[z].n, 0, false);
                }
                ge_ds_ch(&d, '}');
                ge_ds_ch(&d, '}');
            }
            ge_ds_ch(&d, ']');
            ge_ds_ch(&d, '}');
        }
        ge_ds_ch(&d, ']');
        ge_ds_ch(&d, '}');
    }
    ge_ds_ch(&d, ']');
    ge_ds_ch(&d, '}');
    ge_ds_ch(&d, '\n');
    if (d.oom) {
        ge_ds_free(&d);
        return GC_ERR_NOMEM;
    }
    out->s = d.s;
    out->len = d.len;
    return GC_OK;
}

/* ---- Lecture JSON (serde_json, SliceRead) -------------------------------------------------------- */
typedef struct {
    const uint8_t *p;
    size_t n, i;
    bool oom;
    const char *why;
} jp;

#define JERR(j, msg) ((j)->why = (msg), false)

static int jpeek(const jp *j) { return j->i < j->n ? j->p[j->i] : -1; }

/* `parse_whitespace` : rend le prochain octet utile (sans le consommer), -1 en fin. */
static int jws(jp *j)
{
    while (j->i < j->n) {
        uint8_t c = j->p[j->i];
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r')
            j->i++;
        else
            return c;
    }
    return -1;
}

static bool jident(jp *j, const char *rest)
{
    for (const char *q = rest; *q; q++) {
        if (j->i >= j->n) return JERR(j, "fin de texte dans un littéral");
        if (j->p[j->i++] != (uint8_t)*q) return JERR(j, "littéral attendu");
    }
    return true;
}

/* ---- Nombres ---- */
typedef enum { JN_U64, JN_I64, JN_F64 } jn_kind;
typedef struct {
    jn_kind k;
    uint64_t u;
    int64_t i;
    double f;
} jnum;

static bool overflow_u64(uint64_t a, uint64_t b) { return a >= UINT64_MAX / 10 && (a > UINT64_MAX / 10 || b > UINT64_MAX % 10); }
static bool overflow_i32(int32_t a, int32_t b) { return a >= INT32_MAX / 10 && (a > INT32_MAX / 10 || b > INT32_MAX % 10); }

static double pow10_at(int32_t e)
{
    char b[16];
    snprintf(b, sizeof b, "1e%d", (int)e);
    return strtod(b, nullptr);
}

static bool f64_from_parts(jp *j, bool positive, uint64_t sig, int32_t exponent, double *out)
{
    double f = (double)sig;
    for (;;) {
        int64_t a = exponent < 0 ? -(int64_t)exponent : exponent; /* wrapping_abs puis usize */
        if (exponent == INT32_MIN) a = (int64_t)(uint64_t)(uint32_t)INT32_MIN; /* très grand : absent */
        if (a <= 308) {
            double pw = pow10_at((int32_t)a);
            if (exponent >= 0) {
                f *= pw;
                if (isinf(f)) return JERR(j, "nombre hors limites");
            } else {
                f /= pw;
            }
            break;
        }
        if (f == 0.0) break;
        if (exponent >= 0) return JERR(j, "nombre hors limites");
        f /= 1e308;
        exponent += 308;
    }
    *out = positive ? f : -f;
    return true;
}

static int32_t sat_add32(int32_t a, int32_t b)
{
    int64_t r = (int64_t)a + b;
    return r > INT32_MAX ? INT32_MAX : r < INT32_MIN ? INT32_MIN : (int32_t)r;
}

static int32_t wrap_add32(int32_t a, int32_t b) { return (int32_t)(uint32_t)((uint32_t)a + (uint32_t)b); }

static bool parse_exponent(jp *j, bool positive, uint64_t sig, int32_t starting, double *out)
{
    j->i++; /* e */
    bool pos_exp = true;
    int c = jpeek(j);
    if (c == '+')
        j->i++;
    else if (c == '-') {
        j->i++;
        pos_exp = false;
    }
    if (j->i >= j->n) return JERR(j, "fin de texte dans un nombre");
    c = j->p[j->i++];
    if (c < '0' || c > '9') return JERR(j, "nombre invalide");
    int32_t exp = c - '0';
    while ((c = jpeek(j)) >= '0' && c <= '9') {
        j->i++;
        int32_t dg = c - '0';
        if (overflow_i32(exp, dg)) {
            if (sig != 0 && pos_exp) return JERR(j, "nombre hors limites");
            while ((c = jpeek(j)) >= '0' && c <= '9') j->i++;
            *out = positive ? 0.0 : -0.0;
            return true;
        }
        exp = exp * 10 + dg;
    }
    int32_t fin = pos_exp ? sat_add32(starting, exp) : sat_add32(starting, -exp);
    return f64_from_parts(j, positive, sig, fin, out);
}

static bool parse_decimal(jp *j, bool positive, uint64_t sig, int32_t before, double *out)
{
    j->i++; /* . */
    int32_t after = 0;
    int c;
    while ((c = jpeek(j)) >= '0' && c <= '9') {
        uint64_t dg = (uint64_t)(c - '0');
        if (overflow_u64(sig, dg)) {
            int32_t e = wrap_add32(before, after);
            while ((c = jpeek(j)) >= '0' && c <= '9') j->i++;
            c = jpeek(j);
            if (c == 'e' || c == 'E') return parse_exponent(j, positive, sig, e, out);
            return f64_from_parts(j, positive, sig, e, out);
        }
        j->i++;
        sig = sig * 10 + dg;
        after--;
    }
    if (after == 0) return JERR(j, "chiffre attendu après le point");
    int32_t e = wrap_add32(before, after);
    c = jpeek(j);
    if (c == 'e' || c == 'E') return parse_exponent(j, positive, sig, e, out);
    return f64_from_parts(j, positive, sig, e, out);
}

static bool parse_long_integer(jp *j, bool positive, uint64_t sig, double *out)
{
    int32_t e = 0;
    for (;;) {
        int c = jpeek(j);
        if (c >= '0' && c <= '9') {
            j->i++;
            e = wrap_add32(e, 1);
        } else if (c == '.')
            return parse_decimal(j, positive, sig, e, out);
        else if (c == 'e' || c == 'E')
            return parse_exponent(j, positive, sig, e, out);
        else
            return f64_from_parts(j, positive, sig, e, out);
    }
}

static bool parse_number_tail(jp *j, bool positive, uint64_t sig, jnum *out)
{
    int c = jpeek(j);
    if (c == '.') {
        out->k = JN_F64;
        return parse_decimal(j, positive, sig, 0, &out->f);
    }
    if (c == 'e' || c == 'E') {
        out->k = JN_F64;
        return parse_exponent(j, positive, sig, 0, &out->f);
    }
    if (positive) {
        out->k = JN_U64;
        out->u = sig;
    } else {
        int64_t neg = (int64_t)(0 - sig);
        if (neg >= 0) {
            out->k = JN_F64;
            out->f = -(double)sig;
        } else {
            out->k = JN_I64;
            out->i = neg;
        }
    }
    return true;
}

static bool parse_integer(jp *j, bool positive, jnum *out)
{
    if (j->i >= j->n) return JERR(j, "fin de texte dans un nombre");
    int c = j->p[j->i++];
    if (c == '0') {
        int d = jpeek(j);
        if (d >= '0' && d <= '9') return JERR(j, "nombre invalide");
        return parse_number_tail(j, positive, 0, out);
    }
    if (c < '1' || c > '9') return JERR(j, "nombre invalide");
    uint64_t sig = (uint64_t)(c - '0');
    for (;;) {
        int d = jpeek(j);
        if (d >= '0' && d <= '9') {
            uint64_t dg = (uint64_t)(d - '0');
            if (overflow_u64(sig, dg)) {
                out->k = JN_F64;
                return parse_long_integer(j, positive, sig, &out->f);
            }
            j->i++;
            sig = sig * 10 + dg;
        } else
            return parse_number_tail(j, positive, sig, out);
    }
}

/* `deserialize_number` (après les espaces). */
static bool jnumber(jp *j, jnum *out)
{
    int c = jws(j);
    if (c == '-') {
        j->i++;
        return parse_integer(j, false, out);
    }
    if (c >= '0' && c <= '9') return parse_integer(j, true, out);
    return JERR(j, "nombre attendu");
}

static bool jf64(jp *j, double *v)
{
    jnum x;
    if (!jnumber(j, &x)) return false;
    *v = x.k == JN_U64 ? (double)x.u : x.k == JN_I64 ? (double)x.i : x.f;
    return true;
}

static bool ju64(jp *j, uint64_t *v)
{
    jnum x;
    if (!jnumber(j, &x)) return false;
    if (x.k == JN_U64) {
        *v = x.u;
        return true;
    }
    return JERR(j, x.k == JN_I64 ? "entier négatif pour un u64" : "flottant pour un u64");
}

static bool ji64(jp *j, int64_t *v)
{
    jnum x;
    if (!jnumber(j, &x)) return false;
    if (x.k == JN_I64) {
        *v = x.i;
        return true;
    }
    if (x.k == JN_U64 && x.u <= (uint64_t)INT64_MAX) {
        *v = (int64_t)x.u;
        return true;
    }
    return JERR(j, "entier i64 attendu");
}

static bool jbool(jp *j, bool *v)
{
    int c = jws(j);
    if (c == 't') {
        j->i++;
        *v = true;
        return jident(j, "rue");
    }
    if (c == 'f') {
        j->i++;
        *v = false;
        return jident(j, "alse");
    }
    return JERR(j, "booléen attendu");
}

/* ---- Chaînes ---- */
static bool hex4(jp *j, uint32_t *v)
{
    if (j->n - j->i < 4) {
        j->i = j->n;
        return JERR(j, "fin de texte dans un échappement");
    }
    uint32_t r = 0;
    for (int k = 0; k < 4; k++) {
        uint8_t c = j->p[j->i++];
        int h = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (h < 0) return JERR(j, "échappement invalide");
        r = r * 16 + (uint32_t)h;
    }
    *v = r;
    return true;
}

static void push_cp(ge_ds *d, uint32_t cp)
{
    uint8_t b[4];
    size_t n;
    if (cp < 0x80) {
        b[0] = (uint8_t)cp;
        n = 1;
    } else if (cp < 0x800) {
        b[0] = (uint8_t)(0xC0 | (cp >> 6));
        b[1] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        b[0] = (uint8_t)(0xE0 | (cp >> 12));
        b[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        b[2] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        b[0] = (uint8_t)(0xF0 | (cp >> 18));
        b[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
        b[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        b[3] = (uint8_t)(0x80 | (cp & 0x3F));
        n = 4;
    }
    ge_ds_catn(d, (const char *)b, n);
}

/* `parse_str` : chaîne après le guillemet ouvrant, décodée et validée (UTF-8). */
static bool jstr_body(jp *j, ge_ds *d)
{
    for (;;) {
        size_t s = j->i;
        while (j->i < j->n && j->p[j->i] != '"' && j->p[j->i] != '\\' && j->p[j->i] >= 0x20) j->i++;
        ge_ds_catn(d, (const char *)j->p + s, j->i - s);
        if (j->i >= j->n) return JERR(j, "fin de texte dans une chaîne");
        uint8_t c = j->p[j->i++];
        if (c == '"') break;
        if (c != '\\') return JERR(j, "caractère de contrôle dans une chaîne");
        if (j->i >= j->n) return JERR(j, "fin de texte dans un échappement");
        c = j->p[j->i++];
        switch (c) {
        case '"': ge_ds_ch(d, '"'); break;
        case '\\': ge_ds_ch(d, '\\'); break;
        case '/': ge_ds_ch(d, '/'); break;
        case 'b': ge_ds_ch(d, '\b'); break;
        case 'f': ge_ds_ch(d, '\f'); break;
        case 'n': ge_ds_ch(d, '\n'); break;
        case 'r': ge_ds_ch(d, '\r'); break;
        case 't': ge_ds_ch(d, '\t'); break;
        case 'u': {
            uint32_t n1;
            if (!hex4(j, &n1)) return false;
            if (n1 >= 0xDC00 && n1 <= 0xDFFF) return JERR(j, "demi-paire de substitution isolée");
            if (n1 < 0xD800 || n1 > 0xDBFF) {
                push_cp(d, n1);
                break;
            }
            if (j->i >= j->n) return JERR(j, "fin de texte dans un échappement");
            if (j->p[j->i++] != '\\') return JERR(j, "fin d'échappement inattendue");
            if (j->i >= j->n) return JERR(j, "fin de texte dans un échappement");
            if (j->p[j->i++] != 'u') return JERR(j, "fin d'échappement inattendue");
            uint32_t n2;
            if (!hex4(j, &n2)) return false;
            if (n2 < 0xDC00 || n2 > 0xDFFF) return JERR(j, "demi-paire de substitution isolée");
            push_cp(d, (((n1 - 0xD800) << 10) | (n2 - 0xDC00)) + 0x10000);
            break;
        }
        default: return JERR(j, "échappement invalide");
        }
    }
    if (d->oom) {
        j->oom = true;
        return JERR(j, "mémoire");
    }
    if (!ge_utf8_valid(d->s ? d->s : "", d->len)) return JERR(j, "UTF-8 invalide");
    return true;
}

/* `deserialize_string` dans *out. */
static bool jstring(jp *j, ge_string *out)
{
    int c = jws(j);
    if (c != '"') return JERR(j, "chaîne attendue");
    j->i++;
    ge_ds d = {0};
    if (!jstr_body(j, &d)) {
        ge_ds_free(&d);
        return false;
    }
    ge_string_free(out);
    if (!d.s && !str_dup(out, "", 0)) {
        j->oom = true;
        return JERR(j, "mémoire");
    }
    if (d.s) {
        out->s = d.s;
        out->len = d.len;
    }
    return true;
}

/* `ignore_str` (après le guillemet). */
static bool jignore_str(jp *j)
{
    for (;;) {
        while (j->i < j->n && j->p[j->i] != '"' && j->p[j->i] != '\\' && j->p[j->i] >= 0x20) j->i++;
        if (j->i >= j->n) return JERR(j, "fin de texte dans une chaîne");
        uint8_t c = j->p[j->i++];
        if (c == '"') return true;
        if (c != '\\') return JERR(j, "caractère de contrôle dans une chaîne");
        if (j->i >= j->n) return JERR(j, "fin de texte dans un échappement");
        c = j->p[j->i++];
        if (c == 'u') {
            uint32_t v;
            if (!hex4(j, &v)) return false;
        } else if (!(c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't'))
            return JERR(j, "échappement invalide");
    }
}

/* `ignore_integer`, `ignore_decimal`, `ignore_exponent`. */
static bool jignore_number(jp *j)
{
    if (j->i >= j->n) return JERR(j, "fin de texte dans un nombre");
    int c = j->p[j->i++];
    if (c == '0') {
        int d = jpeek(j);
        if (d >= '0' && d <= '9') return JERR(j, "nombre invalide");
    } else if (c >= '1' && c <= '9') {
        while ((c = jpeek(j)) >= '0' && c <= '9') j->i++;
    } else
        return JERR(j, "nombre invalide");
    c = jpeek(j);
    if (c == '.') {
        j->i++;
        int k = 0;
        while ((c = jpeek(j)) >= '0' && c <= '9') {
            j->i++;
            k++;
        }
        if (k == 0) return JERR(j, "chiffre attendu après le point");
        c = jpeek(j);
    }
    if (c == 'e' || c == 'E') {
        j->i++;
        c = jpeek(j);
        if (c == '+' || c == '-') j->i++;
        if (j->i >= j->n) return JERR(j, "fin de texte dans un nombre");
        c = j->p[j->i++];
        if (c < '0' || c > '9') return JERR(j, "nombre invalide");
        while ((c = jpeek(j)) >= '0' && c <= '9') j->i++;
    }
    return true;
}

/* `ignore_value` (itératif, sans limite de profondeur, comme serde_json). */
static bool jignore(jp *j)
{
    /* pile des conteneurs ouverts : '[' ou '{' */
    uint8_t *stack = nullptr;
    size_t depth = 0, cap = 0;
    bool ok = true;
    bool need_value = true;
    for (;;) {
        if (need_value) {
            int c = jws(j);
            if (c < 0) {
                ok = JERR(j, "fin de texte, valeur attendue");
                break;
            }
            if (c == 'n') {
                j->i++;
                ok = jident(j, "ull");
            } else if (c == 't') {
                j->i++;
                ok = jident(j, "rue");
            } else if (c == 'f') {
                j->i++;
                ok = jident(j, "alse");
            } else if (c == '-') {
                j->i++;
                ok = jignore_number(j);
            } else if (c >= '0' && c <= '9') {
                ok = jignore_number(j);
            } else if (c == '"') {
                j->i++;
                ok = jignore_str(j);
            } else if (c == '[' || c == '{') {
                j->i++;
                if (depth == cap) {
                    size_t nc = cap ? cap * 2 : 16;
                    uint8_t *q = realloc(stack, nc);
                    if (!q) {
                        j->oom = true;
                        ok = JERR(j, "mémoire");
                        break;
                    }
                    stack = q;
                    cap = nc;
                }
                stack[depth++] = (uint8_t)c;
                int d = jws(j);
                if (c == '[' && d == ']') {
                    j->i++;
                    depth--;
                } else if (c == '{' && d == '}') {
                    j->i++;
                    depth--;
                } else if (c == '{') {
                    if (d != '"') {
                        ok = JERR(j, d < 0 ? "fin de texte dans un objet" : "clé attendue");
                        break;
                    }
                    j->i++;
                    if (!jignore_str(j)) {
                        ok = false;
                        break;
                    }
                    if (jws(j) != ':') {
                        ok = JERR(j, "« : » attendu");
                        break;
                    }
                    j->i++;
                    continue; /* valeur */
                } else
                    continue; /* premier élément */
            } else {
                ok = JERR(j, "valeur attendue");
            }
            if (!ok) break;
            need_value = false;
        }
        /* après une valeur : fin du conteneur ou séparateur */
        if (depth == 0) break;
        int d = jws(j);
        uint8_t top = stack[depth - 1];
        if (d == ',') {
            j->i++;
            if (top == '[') {
                int e = jws(j);
                if (e == ']') {
                    ok = JERR(j, "virgule finale");
                    break;
                }
                need_value = true;
                continue;
            }
            int e = jws(j);
            if (e != '"') {
                ok = JERR(j, e == '}' ? "virgule finale" : "clé attendue");
                break;
            }
            j->i++;
            if (!jignore_str(j)) {
                ok = false;
                break;
            }
            if (jws(j) != ':') {
                ok = JERR(j, "« : » attendu");
                break;
            }
            j->i++;
            need_value = true;
            continue;
        }
        if ((top == '[' && d == ']') || (top == '{' && d == '}')) {
            j->i++;
            depth--;
            continue;
        }
        ok = JERR(j, d < 0 ? "fin de texte dans un conteneur" : "« , » ou fin de conteneur attendu");
        break;
    }
    free(stack);
    return ok;
}

/* ---- Structures (objet ou tableau) ---- */
typedef bool (*field_fn)(jp *j, void *ctx, size_t idx);

/* `deserialize_struct` : champs `names` (nf), `optional` : bits des champs `Option`. Chaque
 * champ est lu par f(j, ctx, i). */
static bool jstruct(jp *j, const char *const *names, size_t nf, uint32_t optional, field_fn f, void *ctx,
                    uint32_t *set_out)
{
    int c = jws(j);
    uint32_t set = 0;
    if (c == '[') {
        j->i++;
        for (size_t k = 0; k < nf; k++) {
            int d = jws(j);
            if (k > 0) {
                if (d == ']') return JERR(j, "trop peu d'éléments");
                if (d != ',') return JERR(j, "« , » attendu");
                j->i++;
                d = jws(j);
                if (d == ']') return JERR(j, "virgule finale");
            } else if (d == ']')
                return JERR(j, "trop peu d'éléments");
            if (!f(j, ctx, k)) return false;
            set |= 1u << k;
        }
        int d = jws(j);
        if (d == ']') {
            j->i++;
        } else if (d == ',') {
            return JERR(j, "trop d'éléments");
        } else
            return JERR(j, d < 0 ? "fin de texte dans un tableau" : "« ] » attendu");
        if (set_out) *set_out = set;
        return true;
    }
    if (c != '{') return JERR(j, "objet ou tableau attendu");
    j->i++;
    bool first = true;
    for (;;) {
        int d = jws(j);
        if (d == '}') {
            j->i++;
            break;
        }
        if (!first) {
            if (d != ',') return JERR(j, d < 0 ? "fin de texte dans un objet" : "« , » attendu");
            j->i++;
            d = jws(j);
            if (d == '}') return JERR(j, "virgule finale");
        }
        first = false;
        if (d != '"') return JERR(j, d < 0 ? "fin de texte dans un objet" : "clé attendue");
        j->i++;
        ge_ds key = {0};
        if (!jstr_body(j, &key)) {
            ge_ds_free(&key);
            return false;
        }
        size_t idx = nf;
        for (size_t k = 0; k < nf; k++)
            if (strlen(names[k]) == key.len && (key.len == 0 || memcmp(names[k], key.s, key.len) == 0)) {
                idx = k;
                break;
            }
        ge_ds_free(&key);
        if (jws(j) != ':') return JERR(j, "« : » attendu");
        j->i++;
        if (idx == nf) {
            if (!jignore(j)) return false;
            continue;
        }
        if (set & (1u << idx)) return JERR(j, "champ en double");
        if (!f(j, ctx, idx)) return false;
        set |= 1u << idx;
    }
    for (size_t k = 0; k < nf; k++)
        if (!(set & (1u << k)) && !(optional & (1u << k))) return JERR(j, "champ manquant");
    if (set_out) *set_out = set;
    return true;
}

/* `deserialize_seq` : appelle f pour chaque élément (idx = rang). */
static bool jseq(jp *j, field_fn f, void *ctx)
{
    if (jws(j) != '[') return JERR(j, "tableau attendu");
    j->i++;
    size_t k = 0;
    for (;;) {
        int d = jws(j);
        if (d == ']') {
            j->i++;
            return true;
        }
        if (k > 0) {
            if (d != ',') return JERR(j, d < 0 ? "fin de texte dans un tableau" : "« , » attendu");
            j->i++;
            d = jws(j);
            if (d == ']') return JERR(j, "virgule finale");
        }
        if (d < 0) return JERR(j, "fin de texte dans un tableau");
        if (!f(j, ctx, k)) return false;
        k++;
    }
}

/* Tableau de taille fixe (`[f64; 3]`). */
static bool jv3(jp *j, double v[3])
{
    if (jws(j) != '[') return JERR(j, "tableau attendu");
    j->i++;
    for (int k = 0; k < 3; k++) {
        int d = jws(j);
        if (k > 0) {
            if (d == ']') return JERR(j, "trop peu d'éléments");
            if (d != ',') return JERR(j, "« , » attendu");
            j->i++;
            d = jws(j);
            if (d == ']') return JERR(j, "virgule finale");
        } else if (d == ']')
            return JERR(j, "trop peu d'éléments");
        if (!jf64(j, &v[k])) return false;
    }
    int d = jws(j);
    if (d == ']') {
        j->i++;
        return true;
    }
    return JERR(j, d == ',' ? "trop d'éléments" : "« ] » attendu");
}

/* Énumération unité : "nom" ou {"nom": null}. */
static bool jenum(jp *j, const char *const *names, size_t n, int *out)
{
    int c = jws(j);
    bool map = false;
    if (c == '{') {
        map = true;
        j->i++;
        c = jws(j);
    }
    if (c != '"') return JERR(j, map ? "clé attendue" : "variante attendue");
    j->i++;
    ge_ds key = {0};
    if (!jstr_body(j, &key)) {
        ge_ds_free(&key);
        return false;
    }
    int idx = -1;
    for (size_t k = 0; k < n; k++)
        if (strlen(names[k]) == key.len && (key.len == 0 || memcmp(names[k], key.s, key.len) == 0)) idx = (int)k;
    ge_ds_free(&key);
    if (idx < 0) return JERR(j, "variante inconnue");
    if (map) {
        if (jws(j) != ':') return JERR(j, "« : » attendu");
        j->i++;
        if (jws(j) != 'n') return JERR(j, "null attendu");
        j->i++;
        if (!jident(j, "ull")) return false;
        if (jws(j) != '}') return JERR(j, "« } » attendu");
        j->i++;
    }
    *out = idx;
    return true;
}

/* ---- Champs ---- */
static bool f_geo(jp *j, void *ctx, size_t i)
{
    ge_geodetic *g = ctx;
    return jf64(j, i == 0 ? &g->lat : i == 1 ? &g->lon : &g->h);
}

static bool f_epoch(jp *j, void *ctx, size_t i)
{
    ge_epoch *e = ctx;
    return i == 0 ? ji64(j, &e->sec) : jf64(j, &e->frac);
}

static bool f_bump(jp *j, void *ctx, size_t i)
{
    ge_iono_bump *b = ctx;
    double *v[6] = {&b->amplitude_tecu, &b->east_km, &b->north_km, &b->radius_km, &b->speed_east_kmh, &b->speed_north_kmh};
    return jf64(j, v[i]);
}

static bool f_wave(jp *j, void *ctx, size_t i)
{
    ge_iono_wave *w = ctx;
    double *v[4] = {&w->amplitude_tecu, &w->wavelength_km, &w->period_s, &w->azimuth_deg};
    return jf64(j, v[i]);
}

static const char *const BUMP_F[] = {"amplitude_tecu", "east_km", "north_km", "radius_km", "speed_east_kmh", "speed_north_kmh"};
static const char *const WAVE_F[] = {"amplitude_tecu", "wavelength_km", "period_s", "azimuth_deg"};
static const char *const RAYS[] = {"shell", "parallel"};
static const char *const ROLES[] = {"base", "rover"};

static bool f_iono(jp *j, void *ctx, size_t i)
{
    ge_iono_field *f = ctx;
    switch (i) {
    case 0: return jf64(j, &f->shell_km);
    case 1: return jf64(j, &f->vtec_tecu);
    case 2: return jf64(j, &f->grad_east);
    case 3: return jf64(j, &f->grad_north);
    case 4: return jf64(j, &f->drift_tecu_h);
    case 5:
    case 6: {
        bool *has = i == 5 ? &f->has_bump : &f->has_wave;
        if (jws(j) == 'n') {
            j->i++;
            *has = false;
            return jident(j, "ull");
        }
        *has = true;
        return i == 5 ? jstruct(j, BUMP_F, 6, 0, f_bump, &f->bump, nullptr)
                      : jstruct(j, WAVE_F, 4, 0, f_wave, &f->wave, nullptr);
    }
    default: {
        int r;
        if (!jenum(j, RAYS, 2, &r)) return false;
        f->rays = r ? GE_IONO_RAYS_PARALLEL : GE_IONO_RAYS_SHELL;
        return true;
    }
    }
}

static bool f_tropo(jp *j, void *ctx, size_t i)
{
    ge_tropo_field *t = ctx;
    double *v[11] = {&t->zwd_m, &t->grad_east, &t->grad_north, &t->zwd_amplitude, &t->zwd_period_s,
                     &t->wet_scale_height_m, &t->pressure_hpa, &t->pressure_east, &t->pressure_north,
                     &t->gradient_north_m, &t->gradient_east_m};
    return jf64(j, v[i]);
}

static const char *const GEO_F[] = {"lat", "lon", "h"};
static const char *const EPOCH_F[] = {"sec", "frac"};
static const char *const IONO_F[] = {"shell_km", "vtec_tecu", "grad_east", "grad_north", "drift_tecu_h", "bump", "wave", "rays"};
static const char *const TROPO_F[] = {"zwd_m", "grad_east", "grad_north", "zwd_amplitude", "zwd_period_s", "wet_scale_height_m",
                                      "pressure_hpa", "pressure_east", "pressure_north", "gradient_north_m", "gradient_east_m"};
static const char *const ATMO_F[] = {"origin", "t0", "iono", "tropo"};

static bool f_atmo(jp *j, void *ctx, size_t i)
{
    ge_atmosphere *a = ctx;
    switch (i) {
    case 0: return jstruct(j, GEO_F, 3, 0, f_geo, &a->origin, nullptr);
    case 1: return jstruct(j, EPOCH_F, 2, 0, f_epoch, &a->t0, nullptr);
    case 2: {
        /* `Option` absente du texte : None */
        a->iono.has_bump = a->iono.has_wave = false;
        return jstruct(j, IONO_F, 8, (1u << 5) | (1u << 6), f_iono, &a->iono, nullptr);
    }
    default: return jstruct(j, TROPO_F, 11, 0, f_tropo, &a->tropo, nullptr);
    }
}

static bool f_center(jp *j, void *ctx, size_t i)
{
    ge_net_center *c = ctx;
    return jf64(j, i == 0 ? &c->lat_deg : i == 1 ? &c->lon_deg : &c->h_m);
}

/* Tableaux dynamiques : contexte (pointeur vers le tableau, compte, capacité, taille d'élément). */
typedef struct {
    void **arr;
    size_t *n;
    size_t cap, elem;
    field_fn item;
} vec_ctx;

static bool f_vec_item(jp *j, void *ctx, size_t idx)
{
    (void)idx;
    vec_ctx *v = ctx;
    if (*v->n == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 8;
        void *q = realloc(*v->arr, nc * v->elem);
        if (!q) {
            j->oom = true;
            return JERR(j, "mémoire");
        }
        *v->arr = q;
        v->cap = nc;
    }
    void *slot = (char *)*v->arr + *v->n * v->elem;
    memset(slot, 0, v->elem);
    (*v->n)++;
    return v->item(j, slot, 0);
}

static bool jvec(jp *j, void **arr, size_t *n, size_t elem, field_fn item)
{
    vec_ctx v = {arr, n, 0, elem, item};
    return jseq(j, f_vec_item, &v);
}

/* `BTreeMap<String, i64>`. */
static bool jamb(jp *j, ge_sat_record *s)
{
    if (jws(j) != '{') return JERR(j, "objet attendu");
    j->i++;
    size_t cap = 0;
    bool first = true;
    for (;;) {
        int d = jws(j);
        if (d == '}') {
            j->i++;
            return true;
        }
        if (!first) {
            if (d != ',') return JERR(j, d < 0 ? "fin de texte dans un objet" : "« , » attendu");
            j->i++;
            d = jws(j);
            if (d == '}') return JERR(j, "virgule finale");
        }
        first = false;
        if (d != '"') return JERR(j, d < 0 ? "fin de texte dans un objet" : "clé attendue");
        j->i++;
        ge_ds key = {0};
        if (!jstr_body(j, &key)) {
            ge_ds_free(&key);
            return false;
        }
        if (jws(j) != ':') {
            ge_ds_free(&key);
            return JERR(j, "« : » attendu");
        }
        j->i++;
        int64_t v;
        if (!ji64(j, &v)) {
            ge_ds_free(&key);
            return false;
        }
        int rc = amb_insert(s, &cap, key.s ? key.s : "", key.len, v);
        ge_ds_free(&key);
        if (rc != GC_OK) {
            j->oom = true;
            return JERR(j, "mémoire");
        }
    }
}

static const char *const SAT_F[] = {"sat", "az_deg", "el_deg", "stec_tecu", "vtec_tecu", "tropo_m",
                                    "range_m", "sat_clock_m", "orbit_m", "windup_cycles", "amb"};

static bool f_sat(jp *j, void *ctx, size_t i)
{
    ge_sat_record *s = ctx;
    if (i == 0) return jstring(j, &s->sat);
    if (i == 10) {
        /* doublon de champ refusé avant : la table est vide ici */
        return jamb(j, s);
    }
    double *v[10] = {nullptr, &s->az_deg, &s->el_deg, &s->stec_tecu, &s->vtec_tecu, &s->tropo_m,
                     &s->range_m, &s->sat_clock_m, &s->orbit_m, &s->windup_cycles};
    return jf64(j, v[i]);
}

static bool f_sat_item(jp *j, void *slot, size_t i)
{
    (void)i;
    return jstruct(j, SAT_F, 11, 0, f_sat, slot, nullptr);
}

static const char *const EREC_F[] = {"t_s", "ecef", "clock_s", "zhd_m", "zwd_m", "sats"};

static bool f_erec(jp *j, void *ctx, size_t i)
{
    ge_epoch_record *e = ctx;
    switch (i) {
    case 0: return jf64(j, &e->t_s);
    case 1: return jv3(j, e->ecef);
    case 2: return jf64(j, &e->clock_s);
    case 3: return jf64(j, &e->zhd_m);
    case 4: return jf64(j, &e->zwd_m);
    default: return jvec(j, (void **)&e->sats, &e->n_sats, sizeof *e->sats, f_sat_item);
    }
}

static bool f_erec_item(jp *j, void *slot, size_t i)
{
    (void)i;
    return jstruct(j, EREC_F, 6, 0, f_erec, slot, nullptr);
}

static const char *const RT_F[] = {"name", "role", "obs", "lat_deg", "lon_deg", "h_m", "ecef", "east_km",
                                   "north_km", "arp_h_m", "receiver_seed", "moving", "epochs"};

static bool f_rt(jp *j, void *ctx, size_t i)
{
    ge_receiver_truth *r = ctx;
    switch (i) {
    case 0: return jstring(j, &r->name);
    case 1: {
        int k;
        if (!jenum(j, ROLES, 2, &k)) return false;
        r->role = k ? GE_ROLE_ROVER : GE_ROLE_BASE;
        return true;
    }
    case 2: return jstring(j, &r->obs);
    case 3: return jf64(j, &r->lat_deg);
    case 4: return jf64(j, &r->lon_deg);
    case 5: return jf64(j, &r->h_m);
    case 6: return jv3(j, r->ecef);
    case 7: return jf64(j, &r->east_km);
    case 8: return jf64(j, &r->north_km);
    case 9: return jf64(j, &r->arp_h_m);
    case 10: return ju64(j, &r->receiver_seed);
    case 11: return jbool(j, &r->moving);
    default: return jvec(j, (void **)&r->epochs, &r->n_epochs, sizeof *r->epochs, f_erec_item);
    }
}

static bool f_rt_item(jp *j, void *slot, size_t i)
{
    (void)i;
    return jstruct(j, RT_F, 13, 0, f_rt, slot, nullptr);
}

static const char *const NT_F[] = {"format", "start_utc", "start_gps_week", "start_gps_tow", "duration_s",
                                   "interval_s", "seed", "orbit_errors", "noise_code_m", "noise_phase_m",
                                   "center", "plane_radius_km", "atmosphere", "nav", "receivers"};
static const char *const CENTER_F[] = {"lat_deg", "lon_deg", "h_m"};

static bool f_nt(jp *j, void *ctx, size_t i)
{
    ge_network_truth *t = ctx;
    switch (i) {
    case 0: return jstring(j, &t->format);
    case 1: return jstring(j, &t->start_utc);
    case 2: return ji64(j, &t->start_gps_week);
    case 3: return jf64(j, &t->start_gps_tow);
    case 4: return jf64(j, &t->duration_s);
    case 5: return jf64(j, &t->interval_s);
    case 6: return ju64(j, &t->seed);
    case 7: return jbool(j, &t->orbit_errors);
    case 8: return jf64(j, &t->noise_code_m);
    case 9: return jf64(j, &t->noise_phase_m);
    case 10: return jstruct(j, CENTER_F, 3, 0, f_center, &t->center, nullptr);
    case 11: return jf64(j, &t->plane_radius_km);
    case 12: return jstruct(j, ATMO_F, 4, 0, f_atmo, &t->atmosphere, nullptr);
    case 13: return jstring(j, &t->nav);
    default: return jvec(j, (void **)&t->receivers, &t->n_receivers, sizeof *t->receivers, f_rt_item);
    }
}

int ge_network_truth_from_json(const uint8_t *b, size_t n, ge_network_truth *out, ge_string *err)
{
    if ((!b && n) || !out) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    jp j = {b ? b : (const uint8_t *)"", n, 0, false, nullptr};
    bool ok = jstruct(&j, NT_F, 15, 0, f_nt, out, nullptr);
    if (ok && jws(&j) >= 0) ok = JERR(&j, "caractères après la valeur");
    if (ok) return GC_OK;
    ge_network_truth_free(out);
    if (j.oom) return GC_ERR_NOMEM;
    if (err) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s (octet %zu)", j.why ? j.why : "JSON invalide", j.i);
        ge_string_free(err);
        if (!str_dup(err, msg, strlen(msg))) return GC_ERR_NOMEM;
    }
    return GC_ERR_DOMAIN;
}
