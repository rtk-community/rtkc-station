/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Parité : position_report.rs, table Unicode. */
#include <stdlib.h>
#include <string.h>

#include "gc_test/harness.h"
#include "gnss_codec/gc_rs.h"
#include "station/st_position_report.h"
#include "station/st_unicode.h"
#include "st_th.h"

/* Écarts volontaires avec les exemples synthétiques de l'oracle.
 * On contrôle d'abord la nouvelle lecture. Une seconde lecture limitée
 * au libellé ancien permet ensuite de comparer le JSON entier au Rust,
 * y compris pour le contrôle des sommes figées. */
#include <math.h>
#include "gnss_codec/gc_geo.h"

static size_t mixed_frames, partial_heights, arp_only, explicit_heights, damaged_angles;
static void count_cases(void)
{
    fprintf(stderr,
            "Rapports vérifiés séparément : repères mélangés seuls %zu, hauteur à préciser %zu, "
            "hauteur ARP seule %zu, hauteur explicite prioritaire %zu, angle altéré %zu\n",
            mixed_frames, partial_heights, arp_only, explicit_heights, damaged_angles);
}

static bool old_frame(char *text, char *upper)
{
    /* Priorité de lecture de la référence. Laisser tous les synonymes
     * de la première famille, retirer uniquement les noms incompatibles. */
    static const char *const labels[] = {"RGF93",    "ETRF2000", "ETRF2014", "ETRF2020", "ETRS89",
                                         "ITRF2020", "IGS20",    "ITRF2014", "IGB14",    "ITRF2008",
                                         "NAD83",    "GDA2020",  "WGS84",    "WGS 84"};
    static const unsigned groups[] = {1, 1, 2, 3, 1, 4, 4, 5, 5, 6, 7, 8, 9, 9};
    unsigned selected = 0;
    bool mixed = false;
    for (size_t j = 0; j < sizeof groups / sizeof *groups; ++j)
    {
        size_t len = strlen(labels[j]);
        for (char *at = upper; (at = strstr(at, labels[j])) != nullptr; at += len)
        {
            if (!selected) selected = groups[j];
            if (selected == groups[j]) continue;
            memset(text + (at - upper), ' ', len);
            mixed = true;
        }
    }
    return mixed;
}

static bool valid_ground(const st_pr_parsed *p)
{
    if (!p->has_llh || !p->has_ecef || !p->has_arp_llh) return false;
    gc_ecef xyz = gc_llh_to_ecef((gc_llh){p->llh[0], p->llh[1], p->llh[2]});
    return xyz.x == p->ecef[0] && xyz.y == p->ecef[1] && xyz.z == p->ecef[2] &&
           !memcmp(p->llh, p->arp_llh, sizeof p->llh);
}

static bool same_except_frame(const st_pr_parsed *p, const st_pr_parsed *q)
{
    if (p->frame.some || !q->frame.some || p->n_warnings != 3 ||
        strcmp(p->warnings[1].s, "repère non indiqué : précisez-le (RGF93 pour le réseau Centipède)") ||
        q->n_warnings < 2 || strcmp(p->warnings[0].s, q->warnings[0].s) ||
        strcmp(p->warnings[2].s, q->warnings[q->n_warnings - 1].s))
        return false;
    st_pr_parsed expected = *q;
    expected.frame = p->frame;
    expected.warnings = p->warnings;
    expected.n_warnings = p->n_warnings;
    ge_ds a = {0}, b = {0};
    st_pr_json(&a, p);
    st_pr_json(&b, &expected);
    bool ok = !a.oom && !b.oom && a.len == b.len && !memcmp(a.s, b.s, a.len);
    ge_ds_free(&a);
    ge_ds_free(&b);
    return ok;
}

/* Essais IGN où un nombre a été scindé, ou une direction introduite
 * dans un champ numérique. La solution issue du triplet XYZ reste entière.
 * La référence lit le préfixe du nombre, voire une valeur infinie. */
static bool old_angles(char *text, bool *overflow)
{
    static const char *const damaged[][2] = {{"2.9690061ŉ92 deg", "2.9690061 deg"},
                                             {"2.969006ŉ192 deg", "2.969006 deg"},
                                             {"2.969006192 degŉ", "2.969006192 deg"},
                                             {"4😀8.625242623 deg", "4 deg"},
                                             {"48.😀625242623 deg", "48 deg"},
                                             {"48 .625242623 deg", "48 deg"},
                                             {"ŉŉŉ  48.625242623 deg", "48.625242623 deg"},
                                             {"Longitude : -72.024 58 08.42229 E", "Longitude : -72.024"},
                                             {"08.4ŉ2229 E", "08.4 E"},
                                             {"08.4ŉŉŉ2229 W", "08.4 W"}};
    for (size_t j = 0; j < sizeof damaged / sizeof *damaged; ++j)
    {
        char *at = strstr(text, damaged[j][0]);
        if (!at) continue;
        memset(at, ' ', strlen(damaged[j][0]));
        memcpy(at, damaged[j][1], strlen(damaged[j][1]));
        return true;
    }
    char *large = strstr(text, "1111111111111111111111111111111111111111");
    if (large && strspn(large, "1") > 309 && (strstr(large, "8.625242623 deg") || strstr(large, "0 0 1.23 0.010(m)")))
    {
        *overflow = true;
        size_t digits = strspn(large, "1");
        memset(large, ' ', digits);
        /* Reconstituer la latitude IGN non altérée avant de restituer le
         * null de l'oracle, pour ne pas générer une fausse alerte de distance. */
        if (large[digits] == '8') large[digits - 1] = '4';
        return true;
    }
    return false;
}

static bool compare_report(const char *t, size_t n, st_pr_status *result, st_pr_parsed *p, const char *err)
{
    bool ok = *result == ST_PR_OK;
    if (!ok && (*result != ST_PR_ERR || !err ||
                strcmp(err, "aucune position reconnue dans ce texte : saisissez-la à la main")))
        return true;
    bool ign = ok && !strcmp(p->service, "ign");
    if (ok && !ign && strcmp(p->service, "generic")) return true;
    char *text = case_alloc(n + 1), *up = case_alloc(n + 1);
    memcpy(text, t, n);
    text[n] = 0;
    for (size_t i = 0; i <= n; ++i)
        up[i] = text[i] >= 'a' && text[i] <= 'z' ? (char)(text[i] - 32) : text[i];
    bool generic = !ign && !(strstr(up, "OPUS") && strstr(up, "REF FRAME"));
    bool mixed = generic && old_frame(text, up);
    char *height = generic ? strstr(up, "HEIGHT:") : nullptr;
    char *ell = strstr(up, "HAUTEUR ELLIPSO");
    char *hell = strstr(up, "HELL =");
    if (hell && (!ell || hell < ell)) ell = hell;
    bool arp = height && height - up >= 4 && !memcmp(height - 4, "ARP ", 4);
    if (height && (!ell || height < ell))
    {
        char *at = text + (height - up);
        if (arp) memset(at - 4, ' ', 4);
        memcpy(at, "HELL  ", 6);
    }
    else
        height = nullptr;
    bool overflow = false;
    bool angle = (ign || !ok) && old_angles(text, &overflow);
    if (!mixed && !height && !angle) return true;
    st_pr_parsed q;
    const char *reason;
    st_pr_status r = st_pr_parse(text, n, &q, &reason);
    if (r != ST_PR_OK) return r != ST_PR_NOMEM;
    bool use = false;
    if (angle && ign && p->has_ecef && p->has_llh && p->has_arp_llh &&
        (overflow || memcmp(p->llh, q.llh, sizeof p->llh)))
    {
        gc_llh ll = gc_ecef_to_llh((gc_ecef){p->ecef[0], p->ecef[1], p->ecef[2]});
        use = p->llh[0] == ll.lat && p->llh[1] == ll.lon && p->llh[2] == ll.h &&
              !memcmp(p->llh, p->arp_llh, sizeof p->llh) && !p->n_warnings && !memcmp(p->ecef, q.ecef, sizeof p->ecef);
        if (use) damaged_angles++;
    }
    else if (angle && !ok &&
             ((!strcmp(q.service, "generic") && valid_ground(&q)) ||
              (overflow && !strcmp(q.service, "opus") && q.has_arp_height)))
    {
        use = true;
        damaged_angles++;
    }
    else if (!ign && !strcmp(q.service, "generic") && q.has_llh)
    {
        if (!ok && arp && !ell)
        {
            use = q.llh[2] == 0 || q.llh[2] == 1.5;
            if (use) arp_only++;
        }
        else if (ok && height && p->llh[0] == q.llh[0] && p->llh[1] == q.llh[1] &&
                 (mixed ? !p->frame.some
                        : p->frame.some == q.frame.some && (!p->frame.some || !strcmp(p->frame.s.s, q.frame.s.s))))
        {
            if (p->missing_height && !ell && !p->has_llh && !p->has_ecef && !p->has_arp_llh && p->n_warnings == 1 &&
                !strcmp(p->warnings[0].s,
                        "Latitude et longitude conservées. Seule la hauteur ellipsoïdale reste à préciser."))
            {
                use = true;
                partial_heights++;
            }
            else if (ell && p->llh[2] != q.llh[2] && valid_ground(p) &&
                     ((!strncmp(ell, "HELL = 170.5", 12) && p->llh[2] == 170.5) ||
                      (!strncmp(ell, "HAUTEUR ELLIPSO", 15) && p->llh[2] == 170.512)))
            {
                use = true;
                explicit_heights++;
            }
        }
        if (!use && ok && mixed && same_except_frame(p, &q))
        {
            use = true;
            mixed_frames++;
        }
    }
    if (!use)
    {
        st_pr_free(&q);
        return true;
    }
    if (overflow)
    {
        q.llh[0] = q.arp_llh[0] = INFINITY;
        if (!ign)
            for (int i = 0; i < 3; i++)
                q.ecef[i] = NAN;
    }
    if (ok) st_pr_free(p);
    *p = q;
    *result = ST_PR_OK;
    return true;
}

static bool h_report(tr_t *in, sb_t *out)
{
    size_t n;
    const char *t = th_bytes(in, &n);
    st_pr_parsed p;
    const char *err;
    st_pr_status r = st_pr_parse(t, n, &p, &err);
    static bool registered;
    if (!registered)
    {
        if (atexit(count_cases)) return false;
        registered = true;
    }
    if (!compare_report(t, n, &r, &p, err))
    {
        if (r == ST_PR_OK) st_pr_free(&p);
        return false;
    }
    if (r == ST_PR_NOMEM) return false;
    if (r == ST_PR_PANIC)
    {
        sb_tok(out, "P");
        return true;
    }
    if (r == ST_PR_ERR)
    {
        sb_tok(out, "E");
        sb_x(out, err, strlen(err));
        return true;
    }
    ge_ds d = {0};
    st_pr_json(&d, &p);
    sb_x(out, d.s, d.len);
    ge_ds_free(&d);
    st_pr_free(&p);
    return true;
}

static bool h_unicode(tr_t *in, sb_t *out)
{
    (void)tr_u(in);
    size_t n;
    const char *s = th_bytes(in, &n);
    ge_ds up = {0}, low = {0};
    st_str_upper(&up, s, n);
    st_str_lower_simple(&low, s, n);
    uint8_t *props = case_alloc(n + 1);
    size_t k = 0, i = 0;
    while (i < n)
    {
        uint32_t cp;
        size_t l = gc_utf8_decode((const uint8_t *)s + i, n - i, &cp);
        if (!l) return false;
        props[k++] = (uint8_t)(st_is_alphabetic(cp) | (st_is_numeric(cp) << 1));
        i += l;
    }
    sb_x(out, up.s, up.len);
    sb_x(out, props, k);
    sb_x(out, low.s, low.len);
    ge_ds_free(&up);
    ge_ds_free(&low);
    return true;
}

const handler_t RAPPORT_HANDLERS[] = {
    {"st_position_report", h_report},
    {"st_unicode", h_unicode},
    {nullptr, nullptr},
};
