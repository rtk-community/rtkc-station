/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Port de station-core/src/backoff.rs (voir st_backoff.h). */
#include "station/st_backoff.h"

#include <math.h>
#include <string.h>

void st_backoff_init(st_backoff *b) { *b = (st_backoff){0, {0, 0}}; }

void st_backoff_session_ended(st_backoff *b, st_dur connected_for)
{
    if (st_dur_cmp(connected_for, (st_dur){ST_STABLE_AFTER_S, 0}) >= 0) b->attempts = 0;
    b->conflict_total = (st_dur){0, 0};
}

/* f64::clamp (NaN reste NaN), f64::min / f64::max (le NaN cède). */
static double clampf(double x, double lo, double hi)
{
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return x;
}
static double rmin(double a, double b) { return isnan(a) ? b : isnan(b) ? a : (a < b ? a : b); }
static double rmax(double a, double b) { return isnan(a) ? b : isnan(b) ? a : (a > b ? a : b); }

st_backoff_decision st_backoff_next(st_backoff *b, st_cause cause, double jitter)
{
    jitter = clampf(jitter, 0.5, 1.0);
    double min, base, cap;
    switch (cause) {
    case ST_CAUSE_CONFLICT: min = 15.0, base = 15.0, cap = 120.0; break;
    case ST_CAUSE_UNAUTHORIZED: min = 600.0, base = 600.0, cap = 600.0; break;
    case ST_CAUSE_NOT_FOUND: min = 300.0, base = 300.0, cap = 300.0; break;
    default: min = 5.0, base = 5.0, cap = 120.0; break;
    }
    uint32_t a = b->attempts < 16 ? b->attempts : 16;
    double exp = base * ldexp(1.0, (int)a); /* 2f64.powi(a) : puissance de deux exacte */
    double wait = rmax(rmin(exp, cap) * jitter, min);
    if (b->attempts != UINT32_MAX) b->attempts++;
    st_dur w = {0, 0};
    (void)st_dur_from_secs_f64(wait, &w); /* wait dans [5, 600] : toujours représentable */
    if (cause == ST_CAUSE_CONFLICT) {
        if (!st_dur_add(b->conflict_total, w, &b->conflict_total))
            b->conflict_total = (st_dur){UINT64_MAX, 999999999};
    } else {
        b->conflict_total = (st_dur){0, 0};
    }
    return (st_backoff_decision){
        w, cause == ST_CAUSE_CONFLICT &&
               st_dur_cmp(b->conflict_total, (st_dur){ST_CONFLICT_HINT_AFTER_S, 0}) >= 0};
}

uint32_t st_backoff_attempts(const st_backoff *b) { return b->attempts; }

unsigned st_ntrip_response_code(const char *text)
{
    if (!text) return 0;
    size_t first = strcspn(text, "\r\n");
    if ((!strncmp(text, "ERROR", 5) && strchr(" :-\t",text[5])) ||
        (!strncmp(text, "SOURCETABLE", 11) && strchr(" :-\t",text[11]))) {
        const char *word = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
        for (size_t j=1; j+3<=first; ++j) {
            if (!memcmp(text+j,"401",3) && !strchr(word,text[j-1]) &&
                (j+3==first || !strchr(word,text[j+3]))) return 401;
        }
    }
    if (!strncmp(text, "statut HTTP ", 12)) text += 12;
    else if (!strncmp(text, "HTTP/", 5)) {
        text = memchr(text, ' ', first);
        if (!text) return 0;
    } else if (!strncmp(text, "ERROR - ", 8)) text += 8;
    else if (!strncmp(text, "ICY ", 4)) text += 4;
    while (*text == ' ' || *text == '\t') text++;
    unsigned code = 0;
    for (size_t j = 0; j < 3; j++) {
        if (text[j] < '0' || text[j] > '9') return 0;
        code = code * 10u + (unsigned)(text[j] - '0');
    }
    return !text[3] || strchr(" \t\r\n:", text[3]) ? code : 0;
}

st_cause st_backoff_classify(st_ntrip_error e, const char *detail)
{
    switch (e) {
    case ST_NTRIP_UNAUTHORIZED: return ST_CAUSE_UNAUTHORIZED;
    case ST_NTRIP_MOUNTPOINT_NOT_FOUND: return ST_CAUSE_NOT_FOUND;
    case ST_NTRIP_CONFLICT: return ST_CAUSE_CONFLICT;
    case ST_NTRIP_BAD_RESPONSE:
        return st_ntrip_response_code(detail) == 409 ? ST_CAUSE_CONFLICT : ST_CAUSE_DISCONNECT;
    default: return ST_CAUSE_DISCONNECT;
    }
}
