/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/position.rs (voir st_position.h). */
#include "station/st_position.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gnss_codec/gc_geo.h"
#include "station/st_unicode.h"
#include "st_util.h"

static void llh_of(const double e[3], double o[3])
{
    gc_llh l = gc_ecef_to_llh((gc_ecef){e[0], e[1], e[2]});
    o[0] = l.lat;
    o[1] = l.lon;
    o[2] = l.h;
}

static void add_enu(const double e[3], const double d[3], double o[3])
{
    double l[3];
    llh_of(e, l);
    double la = gc_to_radians(l[0]), lo = gc_to_radians(l[1]);
    double sa = sin(la), ca = cos(la), so = sin(lo), co = cos(lo);
    o[0] = e[0] - so * d[0] - sa * co * d[1] + ca * co * d[2];
    o[1] = e[1] + co * d[0] - sa * so * d[1] + ca * so * d[2];
    o[2] = e[2] + ca * d[1] + sa * d[2];
}

static bool enu3(const sj *v, double o[3])
{
    if (!v || v->kind != SJ_ARR || v->a.n != 3) return false;
    for (int k = 0; k < 3; k++)
        if (!sj_as_f64(v->a.v[k], &o[k])) return false;
    return true;
}

static sj *f3(const double v[3])
{
    sj *a = sj_arr();
    for (int k = 0; a && k < 3; k++)
        if (!sj_push(a, sj_f64(v[k]))) {
            sj_free(a);
            return nullptr;
        }
    return a;
}

static sj *mm(const double d[3])
{
    double m[3];
    for (int k = 0; k < 3; k++) m[k] = round(d[k] * 10000.0) / 10.0;
    return f3(m);
}

static sj *clone_or_null(const sj *v) { return v ? sj_clone(v) : sj_null(); }

static bool push_method(sj *methods, const char *name, const char *label, const sj *v, const double *declared,
                        bool precise)
{
    double d[3];
    if (!enu3(sj_get(v, "offset_enu_m"), d)) return true;
    double pos[3];
    if (declared) add_enu(declared, d, pos);
    const char *st = nullptr;
    size_t stn = 0;
    if (!sj_as_str(sj_get(v, "status"), &st, &stn)) {
        st = nullptr;
        (void)sj_as_str(sj_get(v, "verdict"), &st, &stn);
    }
    double su;
    bool has_su = sj_as_f64(sj_get(v, "sigma_u_m"), &su);
    sj *o = sj_obj();
    bool ok = o && sj_set(o, "method", sj_str(name)) && sj_set(o, "label", sj_str(label)) &&
              sj_set(o, "status", st ? sj_strn(st, stn) : sj_null()) && sj_set(o, "offset_enu_mm", mm(d)) &&
              sj_set(o, "sigma_u_mm", has_su ? sj_f64(round(su * 10000.0) / 10.0) : sj_null());
    if (ok) {
        double l[3];
        if (precise && declared) llh_of(pos, l);
        ok = sj_set(o, "ecef", precise && declared ? f3(pos) : sj_null()) &&
             sj_set(o, "llh", precise && declared ? f3(l) : sj_null());
    }
    if (!ok) {
        sj_free(o);
        return false;
    }
    return sj_push(methods, o);
}

static sj *hub_view(const sj *pc, const double *declared, bool precise)
{
    sj *methods = sj_arr();
    if (!methods) return nullptr;
    const sj *m = sj_get(pc, "methods");
    const sj *ppp = sj_get(m, "ppp"), *net = sj_get(m, "network"), *rtk = sj_get(m, "rtk_links");
    bool ok = true;
    if (ppp && ppp->kind == SJ_OBJ) ok &= push_method(methods, "ppp", "PPP calculé par le hub", ppp, declared, precise);
    if (ok && net && net->kind == SJ_OBJ)
        ok &= push_method(methods, "network", "réseau de stations voisines", net, declared, precise);
    for (size_t k = 0; ok && rtk && rtk->kind == SJ_ARR && k < rtk->a.n; k++) {
        const sj *l = rtk->a.v[k];
        const char *r;
        size_t rn;
        ge_ds lab = {0};
        ge_ds_cat(&lab, "ligne de base RTK depuis ");
        if (sj_as_str(sj_get(l, "reference"), &r, &rn))
            ge_ds_catn(&lab, r, rn);
        else
            ge_ds_ch(&lab, '?');
        ok = !lab.oom && push_method(methods, "rtk", lab.s, l, declared, precise);
        ge_ds_free(&lab);
    }
    double s[3];
    sj *o = sj_obj();
    ok = ok && o && sj_set(o, "verdict", clone_or_null(sj_get(pc, "verdict"))) &&
         sj_set(o, "observed_at_utc", clone_or_null(sj_get(pc, "observed_at_utc"))) && sj_set(o, "methods", methods);
    methods = nullptr;
    ok = ok && sj_set(o, "suggested_delta_enu_mm", enu3(sj_get(pc, "suggested_delta_enu_m"), s) ? mm(s) : sj_null());
    sj_free(methods);
    if (!ok) {
        sj_free(o);
        return nullptr;
    }
    return o;
}

static bool str_eq(const sj *v, const char *s)
{
    const char *p;
    size_t n;
    return sj_as_str(v, &p, &n) && n == strlen(s) && memcmp(p, s, n) == 0;
}

static sj *opt_str(const char *s) { return s ? sj_str(s) : sj_null(); }

sj *st_position_view(const st_config *cfg, const sj *status, bool precise)
{
    sj *pipes = sj_arr();
    st_station_rewrite empty;
    memset(&empty, 0, sizeof empty);
    for (size_t pi = 0; pipes && pi < cfg->n_pipelines; pi++) {
        const st_pipeline *p = &cfg->pipelines[pi];
        const st_station_rewrite *st = p->has_station ? &p->station : &empty;
        double ecef[3];
        bool has = st_station_position_ecef(st, ecef);
        /* convention */
        ge_sv ant = ge_sv_trim(ge_sv_cstr(st->antenna ? st->antenna : ""));
        const char *point;
        ge_ds text = {0};
        if (!ant.n) {
            point = "unknown";
            ge_ds_cat(&text, "Antenne non déclarée : la position est diffusée telle quelle dans la 1005 ; déclarez "
                             "l'antenne (Réglages, « Position et antenne ») pour que le hub sache si c'est l'ARP ou "
                             "un centre de phase.");
        } else {
            ge_ds up = {0};
            st_str_upper(&up, ant.p, ant.n);
            ge_ds_catn(&up, "", 0);
            bool adv = strstr(up.s, "ADVNULLANTENNA") != nullptr;
            ge_ds_free(&up);
            if (adv) {
                point = "phase_center";
                ge_ds_cat(&text, "Convention ADVNULLANTENNA (réseau Centipède) : la position déclarée est un centre de "
                                 "phase moyen, sans décalage d'antenne ; la 1005 la porte telle quelle.");
            } else {
                point = "arp";
                ge_ds_cat(&text, "Position de l'ARP (point de référence de l'antenne ");
                ge_ds_sv(&text, ant);
                ge_ds_cat(&text, ") : la 1005 porte l'ARP, la 1006 la hauteur d'antenne, les rovers appliquent le "
                                 "modèle d'antenne.");
            }
        }
        sj *hub = nullptr;
        const sj *hubs = sj_get(status, "hubs");
        for (size_t k = 0; hubs && hubs->kind == SJ_ARR && k < hubs->a.n; k++) {
            if (!str_eq(sj_get(hubs->a.v[k], "pipeline"), p->id)) continue;
            const sj *b = sj_get(sj_get(sj_get(hubs->a.v[k], "resources"), "position_check"), "body");
            if (b && b->kind == SJ_OBJ) hub = hub_view(b, has ? ecef : nullptr, precise);
            else hub = sj_null();
            break;
        }
        if (!hub) hub = sj_null();
        sj *aut = nullptr;
        const sj *pl = sj_get(status, "pipelines");
        for (size_t k = 0; pl && pl->kind == SJ_ARR && k < pl->a.n; k++)
            if (str_eq(sj_get(pl->a.v[k], "id"), p->id)) {
                aut = clone_or_null(sj_get(pl->a.v[k], "autonomous_position"));
                break;
            }
        if (!aut) aut = sj_null();
        sj *ec = sj_null(), *ll = sj_null();
        if (precise && has) {
            sj_free(ec);
            sj_free(ll);
            double r[3], l[3];
            for (int z = 0; z < 3; z++) r[z] = round(ecef[z] * 1e4) / 1e4;
            ec = f3(r);
            llh_of(ecef, l);
            l[0] = round(l[0] * 1e9) / 1e9;
            l[1] = round(l[1] * 1e9) / 1e9;
            l[2] = round(l[2] * 1e4) / 1e4;
            ll = f3(l);
        }
        sj *o = sj_obj();
        bool ok = o && !text.oom && sj_set(o, "id", sj_str(p->id)) && sj_set(o, "declared", sj_bool(has)) &&
                  sj_set(o, "form", sj_str(st->has_ecef ? "ecef" : st->has_llh ? "llh" : "none")) &&
                  sj_set(o, "frame", opt_str(st->frame)) && sj_set(o, "origin", opt_str(st->origin)) &&
                  sj_set(o, "antenna", opt_str(st->antenna)) &&
                  sj_set(o, "antenna_height_m", st->has_antenna_height ? sj_f64(st->antenna_height_m) : sj_null()) &&
                  sj_set(o, "point", sj_str(point)) && sj_set(o, "convention", sj_strn(text.s, text.len)) &&
                  sj_set(o, "ecef", ec) && sj_set(o, "llh", ll) && sj_set(o, "hub", hub) && sj_set(o, "autonomous", aut);
        ge_ds_free(&text);
        if (!ok || !sj_push(pipes, o)) {
            if (!ok) sj_free(o);
            sj_free(pipes);
            return nullptr;
        }
    }
    sj *v = sj_obj();
    if (!v || !pipes || !sj_set(v, "precise", sj_bool(precise)) || !sj_set(v, "pipelines", pipes)) {
        sj_free(v);
        return nullptr;
    }
    return v;
}
