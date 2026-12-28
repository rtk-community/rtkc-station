/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_hub_avis.h"
#include "gnss_codec/gc_geo.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *st_avis_str(const sj *o, const char *k) {
  const char *s;
  size_t n;
  return sj_as_str(sj_get(o, k), &s, &n) && strlen(s) == n ? s : "";
}
int64_t st_avis_num(const sj *o, const char *k) {
  int64_t n;
  return sj_as_i64(sj_get(o, k), &n) ? n : 0;
}
static bool is(const sj *o, const char *k, const char *s) {
  return !strcmp(st_avis_str(o, k), s);
}
static int64_t date(const sj *o, const char *k, int64_t now) {
  const char *s = st_avis_str(o, k);
  int64_t ms;
  int32_t off;
  return st_parse_rfc3339(s, strlen(s), &ms, &off) && ms > 0 && ms <= now ? ms
                                                                          : 0;
}
/* Date d'un événement : « at_utc » (contrat 11), « at » en repli. Une horloge du hub en avance de dix
 * minutes au plus ne fait pas perdre l'événement. */
static int64_t event_date(const sj *e, int64_t now) {
  const char *k = *st_avis_str(e, "at_utc") ? "at_utc" : "at";
  int64_t ms = date(e, k, now + 600000);
  return ms > now ? now : ms;
}
static bool recent(int64_t at, int64_t now, int64_t seconds) {
  return at > 0 && at <= now && seconds > 0 && (now - at) / 1000 < seconds;
}
static bool fresh(const sj *r, int64_t now, int64_t max) {
  int64_t s = st_avis_num(r, "stale_after_s");
  return recent(st_avis_num(r, "fetched_ms"), now, s > 0 && s < max ? s : max);
}
static bool vector(const sj *v, double d[3]) {
  if (sj_len(v) != 3)
    return false;
  for (size_t i = 0; i < 3; i++)
    if (!sj_as_f64(sj_at(v, i), d + i) || !isfinite(d[i]) || fabs(d[i]) > 1e6)
      return false;
  return true;
}
static double norm(const double d[3]) { return hypot(hypot(d[0], d[1]), d[2]); }
static const sj *last(const sj *log, const char *id) {
  for (size_t i = sj_len(log); i-- > 0;)
    if (is(sj_at(log, i), "pipeline", id))
      return sj_at(log, i);
  return nullptr;
}
static const sj *gen(const sj *gens, int64_t ref) {
  const sj *list = sj_get(gens, "generations");
  for (size_t i = 0; i < sj_len(list); i++) {
    const sj *g = sj_at(list, i);
    if (is(g, "kind", "reference") && st_avis_num(g, "generation") == ref)
      return g;
  }
  return nullptr;
}
/* Repères : noms du hub, noms écrits par l'import d'un rapport et formes courtes saisies à la main,
 * ponctuation et casse indifférentes. WGS84 est à part : un fichier RTKLIB l'écrit quel que soit le
 * repère réel. */
enum { INCONNU, WGS84, ITRF2020, ITRF2014, ITRF2008, ETRF2000, ETRF2014, ETRF2020, NAD83, GDA2020 };
static const struct {
  const char *name;
  int family;
} FRAMES[] = {
    {"ITRF2020", ITRF2020}, {"ITRF20", ITRF2020},   {"IGS20", ITRF2020},
    {"IGB20", ITRF2020},    {"ITRF", ITRF2020},     {"ITRF2014", ITRF2014},
    {"ITRF14", ITRF2014},   {"IGS14", ITRF2014},    {"IGB14", ITRF2014},
    {"ITRF2008", ITRF2008}, {"ITRF08", ITRF2008},   {"IGS08", ITRF2008},
    {"IGB08", ITRF2008},    {"ETRF2000", ETRF2000}, {"ETRS89", ETRF2000},
    {"RGF93", ETRF2000},    {"RGF93V1", ETRF2000},  {"RGF93V2", ETRF2000},
    {"RGF93V2B", ETRF2000}, {"ETRF2014", ETRF2014}, {"ETRF2020", ETRF2020},
    {"NAD83", NAD83},       {"GDA2020", GDA2020},   {"WGS84", WGS84},
};
static int family(const char *s, size_t n, char k[64]) {
  size_t len = 0;
  bool strange = false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
      if (len < 63) k[len++] = c;
      else strange = true;
    } else if ((unsigned char)c >= 128) {
      strange = true;
    }
  }
  k[len] = '\0';
  for (size_t i = 0; !strange && i < sizeof FRAMES / sizeof *FRAMES; i++)
    if (!strcmp(k, FRAMES[i].name)) return FRAMES[i].family;
  return INCONNU;
}
/* Le nom, puis celui que donne la parenthèse finale : « ITRF2020 (IGS20) ». Une parenthèse qui ne nomme
 * pas de repère (« R14 », une époque) ne compte pas. */
static size_t families(const char *s, int f[2]) {
  static const char *const MARKS[] = {"TRF", "TRS", "IGS", "IGB", "RGF", "WGS", "NAD", "GDA"};
  char k[64];
  size_t n = strcspn(s, "(");
  f[0] = family(s, n, k);
  if (!s[n]) return 1;
  f[1] = family(s + n, strlen(s + n), k);
  if (f[1] != INCONNU) return 2;
  for (size_t i = 0; i < sizeof MARKS / sizeof *MARKS; i++)
    if (strstr(k, MARKS[i])) return 2;
  return 1;
}
typedef enum { SAME, MISSING, DOUBTFUL, DIFFERENT } relation;
static relation compare(int a, int b) {
  if (a == INCONNU || b == INCONNU) return DOUBTFUL;
  if ((a == WGS84 || a == ITRF2020) && (b == WGS84 || b == ITRF2020))
    return a == WGS84 || b == WGS84 ? MISSING : SAME;
  return a == b ? SAME : DIFFERENT;
}
static relation frames(const sj *pc, const char *frame) {
  const char *hub = st_avis_hub_frame(pc);
  if (!*hub || !frame || !*frame) return MISSING;
  int a[2], b[2];
  size_t n = families(hub, a), m = families(frame, b);
  if (a[0] == INCONNU && !strcmp(hub, frame)) return SAME;
  relation r = compare(a[0], b[0]);
  for (size_t i = 0; i < n; i++)
    for (size_t j = 0; j < m; j++)
      if (compare(a[i], b[j]) != r) return DOUBTFUL;
  return r;
}
const char *st_avis_hub_frame(const sj *pc) {
  const char *rf = st_avis_str(sj_get(pc,"reference"), "ref_frame");
  return *rf ? rf : st_avis_str(pc, "ref_frame");
}
bool st_avis_large(const sj *pc) {
  double d[3];
  return vector(sj_get(pc, "suggested_delta_enu_m"), d) && norm(d) > 0.30;
}
bool st_avis_frame_unknown(const sj *pc, const char *frame) {
  double d[3];
  const sj *delta = sj_get(pc, "suggested_delta_enu_m");
  if (sj_is_null(delta) && !*st_avis_str(pc, "suggested_delta_basis"))
    return false;
  relation r = frames(pc, frame);
  return r == DOUBTFUL ||
         (r == MISSING && (!is(pc, "suggested_delta_basis", "network") ||
                           (!sj_is_null(delta) && !vector(delta, d)) || st_avis_large(pc)));
}
bool st_avis_different_frame(const sj *pc, const char *frame) {
  return frames(pc, frame) == DIFFERENT;
}
bool st_avis_notify(const sj *event, int64_t now) {
  return recent(event_date(event, now), now, 86400);
}
bool st_avis_read_key(char key[512], const sj *hub, const char *id) {
  const char *instance = st_avis_str(hub, "hub_instance_id");
  int n = snprintf(key,512,"%zu:%s:%s",strlen(instance),instance,id);
  return *instance && *id && n > 0 && n < 512;
}
bool st_avis_blocked(const sj *pc, const sj *log, const char *id,
                     const char *frame, const sj *gens, int64_t now) {
  const sj *r = sj_get(pc, "reference"), *prev = last(log, id);
  if (st_avis_different_frame(pc,frame) ||
      is(pc, "suggested_delta_basis", "network+hub_reference"))
    return true;
  if (!prev)
    return false;
  int64_t ref, old;
  if ((!sj_as_i64(sj_get(r, "reference_generation"), &ref) &&
       !sj_as_i64(sj_get(r, "generation"), &ref)) ||
      !sj_as_i64(sj_get(prev, "reference_generation"), &old) || ref <= old)
    return true;
  if (!is(pc, "suggested_delta_basis", "network"))
    return false;
  int64_t start = date(gen(gens, ref), "started_at_utc", now);
  if (!gen(gens, ref)) start = date(prev,"at_utc",now);
  int64_t calc =
      date(sj_get(sj_get(pc, "methods"), "network"), "observed_at_utc", now);
  return !start || calc <= start;
}
static sj *add(sj *out, const sj *hub, const st_pipeline *p, const char *kind,
               const char *level, int rank, int64_t since) {
  sj *o = sj_obj();
  if (!o || !sj_push(out, o))
    return nullptr;
  sj_set(o, "kind", sj_str(kind));
  sj_set(o, "level", sj_str(level));
  sj_set(o, "chain", sj_str(p->id));
  sj_set(o, "hub", sj_str(st_avis_str(hub, "url")));
  sj_set(o, "instance", sj_str(st_avis_str(hub, "hub_instance_id")));
  sj_set(o, "rank", sj_i64(rank));
  sj_set(o, "since", sj_i64(since));
  return o;
}
static int cmp(const void *a, const void *b) {
  const sj *x = *(sj *const *)a, *y = *(sj *const *)b;
  int64_t r = st_avis_num(x, "rank"), s = st_avis_num(y, "rank"),
          t = st_avis_num(x, "since"), u = st_avis_num(y, "since");
  return r != s ? (r < s ? -1 : 1) : (t < u) - (t > u);
}
void st_avis_sort(sj *out) {
  if (out && out->kind == SJ_ARR && out->a.n > 1)
    qsort(out->a.v, out->a.n, sizeof(sj *), cmp);
}

static sj *llh(const double p[3], bool ecef) {
  gc_llh l = ecef ? gc_ecef_to_llh((gc_ecef){p[0], p[1], p[2]})
                  : (gc_llh){p[0], p[1], p[2]};
  sj *v = sj_arr();
  sj_push(v, sj_f64(l.lat));
  sj_push(v, sj_f64(l.lon));
  sj_push(v, sj_f64(l.h));
  return v;
}
/* Chaque référence ne compte qu'une fois. L'heure du calcul réseau ne date pas
 * la mesure. */
static size_t neighbours(const sj *links, const double net[3], int64_t now,
                         int64_t *at, size_t *past) {
  sj *seen = sj_obj(), *old = sj_obj();
  int64_t latest = 0;
  for (size_t i = 0; i < sj_len(links); i++) {
    const sj *l = sj_at(links, i);
    const char *id = st_avis_str(l, "reference");
    double d[3];
    int64_t t = date(l, "observed_at_utc", now);
    if (!t || !*id || !is(l, "status", "fixed") ||
        !vector(sj_get(l, "offset_enu_m"), d))
      continue;
    double diff[] = {d[0] - net[0], d[1] - net[1], d[2] - net[2]};
    if (norm(diff) >= norm(d))
      continue;
    if (t > latest)
      latest = t;
    sj_set(old, id, sj_bool(true));
    if (recent(t, now, 600))
      sj_set(seen, id, sj_bool(true));
  }
  size_t n = sj_len(seen);
  *past = sj_len(old);
  *at = latest;
  sj_free(seen);
  sj_free(old);
  return n;
}
void st_hub_avis(sj *out, const sj *hub, const st_pipeline *p, int64_t now,
                 int64_t changed, const sj *log, int64_t read, bool precise) {
  const sj *res = sj_get(hub, "resources"), *st = sj_get(res, "status"),
           *pos = sj_get(res, "position_check");
  const sj *pc = sj_get(pos, "body"), *methods = sj_get(pc, "methods"),
           *network = sj_get(methods, "network");
  const sj *ppp = sj_get(methods, "ppp"), *ev = sj_get(hub, "events"),
           *q = nullptr, *cor = nullptr, *ver = nullptr;
  const sj *gens = sj_get(sj_get(res, "generations"), "body"),
           *ref = sj_get(pc, "reference");
  int64_t rg = st_avis_num(ref, "reference_generation");
  const sj *g = gen(gens, rg);
  bool critical = false, alert = false, offset = false;
  for (size_t i = 0; i < sj_len(ev); i++) {
    const sj *e = sj_at(ev, i), *d = sj_get(e, "data");
    if (is(e, "type", "state_changed"))
      q = is(d, "to", "quarantine") ? e : nullptr;
    if (is(e, "type", "reference_changed"))
      cor = !is(d, "source", "rtcm1005") &&
                    st_avis_num(d, "reference_generation") == rg
                ? e
                : nullptr;
    if (is(e, "type", "position_verdict"))
      ver = is(d, "verdict", "moved") ? e : nullptr;
    if (is(d, "alert","ppp:offset") ||
        !strncmp(st_avis_str(d,"alert"), "ppp:offset:", 11)) {
      if (is(e, "type","alert_opened")) offset = true;
      if (is(e, "type","alert_closed")) offset = false;
    }
    if (!strncmp(st_avis_str(d, "alert"), "watch:moved:", 12)) {
      if (is(e, "type", "alert_opened")) {
        alert = true;
        critical = is(d, "level", "critical");
      }
      if (is(e, "type", "alert_closed"))
        alert = critical = false;
    }
    if (is(e, "type", "operator_message") && st_avis_num(e, "seq") > read &&
        *st_avis_str(e, "message")) {
      int r = is(e, "severity", "critical")  ? 3
              : is(e, "severity", "warning") ? 7
                                             : 10;
      sj *o = add(out, hub, p, "message",
                  r == 3   ? "critical"
                  : r == 7 ? "warning"
                           : "info",
                  r, event_date(e, now));
      char key[512];
      if (st_avis_read_key(key, hub, p->id)) sj_set(o,"read_key",sj_str(key));
      sj_set(o, "seq", sj_i64(st_avis_num(e, "seq")));
      sj_set(o, "message", sj_str(st_avis_str(e, "message")));
    }
  }
  bool moved = is(network, "verdict", "moved"), ident = false;
  bool valid = sj_as_bool(sj_get(network, "identifiable"), &ident) && ident;
  double d[3];
  int64_t at = 0;
  size_t past = 0;
  const sj *enu = sj_get(network, "offset_enu_m");
  size_t n = vector(enu, d)
                 ? neighbours(sj_get(methods, "rtk_links"), d, now, &at, &past)
                 : 0;
  bool quarantine = is(sj_get(st, "body"), "state", "quarantine"),
       ok = fresh(pos, now, 600);
  const char *reason = st_avis_str(sj_get(q, "data"), "reason");
  if (quarantine) {
    bool live = fresh(st, now, 30);
    sj *o = add(out, hub, p, "quarantine", live ? "critical" : "unknown",
                live ? 1 : 11, event_date(q, now));
    sj_set(o, "mountpoint", sj_str(st_avis_str(sj_get(st,"body"),"mountpoint")));
    sj_set(o, "reason", sj_str(reason));
    sj_set(o, "fetched_ms", sj_i64(st_avis_num(st, "fetched_ms")));
    if (at) {
      sj_set(o, "enu", sj_clone(enu));
      sj_set(o, "measured_at", sj_i64(at));
      sj_set(o, "neighbours", sj_u64(past));
    }
  }
  if ((moved || alert || offset) &&
      !(quarantine && (!strcmp(reason, "moved") || !*reason))) {
    const char *kind = "unknown";
    int rank = 11;
    if (ok && moved && valid && n) {
      kind = n > 1 ? "moved" : "watch";
      rank = n > 1 && critical ? 2 : 5;
    } else if (ok && !n && (alert || offset) && is(ppp, "status", "fixed") &&
               vector(sj_get(ppp, "offset_enu_m"), d) &&
               recent(date(ppp, "observed_at_utc", now), now, 600)) {
      kind = "ppp";
      rank = 5;
      enu = sj_get(ppp, "offset_enu_m");
      at = date(ppp, "observed_at_utc", now);
    }
    int64_t since = date(pc, "since_utc", now);
    if (!since)
      since = date(network, "since_utc", now);
    sj *o = add(out, hub, p, kind,
                rank == 2   ? "critical"
                : rank == 5 ? "warning"
                            : "unknown",
                rank, since ? since : event_date(ver, now));
    sj_set(o, "neighbours", sj_u64(valid ? n : 0));
    sj_set(o, "measured_at", sj_i64(at));
    if (at)
      sj_set(o, "enu", sj_clone(enu));
    if (ver)
      sj_set(o, "verdict_data", sj_clone(sj_get(ver, "data")));
  }
  const sj *delta = sj_get(pc, "suggested_delta_enu_m");
  bool mixed = is(pc, "suggested_delta_basis", "network+hub_reference");
  if ((mixed || is(pc, "suggested_delta_basis", "hub_reference")) &&
      vector(delta, d) && norm(d) > 0) {
    int64_t when = date(g, "started_at_utc", now);
    if (!when)
      when = event_date(cor, now);
    const char *src = st_avis_str(ref, "source");
    if (!*src)
      src = st_avis_str(sj_get(cor, "data"), "source");
    bool blocked = st_avis_blocked(pc, log, p->id, p->station.frame, gens, now);
    bool pending = blocked && last(log, p->id) &&
                   st_avis_num(last(log, p->id), "reference_generation") >= rg;
    sj *o = add(out, hub, p, "corrected",
                !ok       ? "unknown"
                : pending ? "info"
                          : "warning",
                !ok       ? 11
                : pending ? 10
                          : 6,
                when);
    sj_set(o, "adopted",
           sj_bool(changed > 0 && when > changed && *src &&
                   strcmp(src, "rtcm1005")));
    sj_set(o, "source", sj_str(src));
    sj_set(o, "by", sj_str(st_avis_str(sj_get(cor, "data"), "by")));
    sj_set(o, "ref_frame", sj_str(st_avis_hub_frame(pc)));
    if (blocked || !ok || norm(d)>5)
      sj_set(o, "block_reason", sj_str(st_avis_different_frame(pc,p->station.frame)
             ? "frame" : "pending"));
    if (pending)
      sj_set(o, "sent_at", sj_i64(date(last(log, p->id), "at_utc", now)));
    sj_set(o, "enu", sj_clone(delta));
    sj_set(o, "large", sj_bool(st_avis_large(pc)));
    double xyz[3], nw[3];
    bool ecef;
    ge_ds err = {0};
    bool declared =
        p->has_station && st_station_position_ecef(&p->station, xyz);
    sj_set(o, "declared", sj_bool(declared));
    if (st_avis_frame_unknown(pc, p->station.frame))
      sj_set(o, "frame_check", sj_bool(true));
    sj_set(o, "align", sj_bool(ok && declared && !blocked && norm(d) <= 5));
    if (precise && declared && !mixed &&
        st_correction_shifted(&p->station, d, &ecef, nw, &err)) {
      sj_set(o, "old", llh(xyz, true));
      sj_set(o, "new", llh(nw, ecef));
    }
    ge_ds_free(&err);
    size_t count = 0;
    for (size_t i = 0; i < p->n_outputs; i++)
      if (p->outputs[i].enabled && p->outputs[i].kind == ST_OUT_NTRIP)
        count++;
    sj_set(o, "outputs", sj_u64(count));
  }
  const sj *advice = sj_get(res, "stream_advice"),
           *findings = sj_get(sj_get(advice, "body"), "findings");
  for (size_t j = 0; fresh(advice, now, 600) && j < sj_len(findings); j++) {
    const sj *f = sj_at(findings, j);
    if (is(f, "severity", "warning") && *st_avis_str(f, "effect")) {
      sj *o = add(out, hub, p, "advice", "warning", 8,
                  st_avis_num(advice, "fetched_ms"));
      sj_set(o, "message", sj_str(st_avis_str(f, "effect")));
      break;
    }
  }
  const sj *prev = last(log, p->id);
  int64_t sent = date(prev, "at_utc", now);
  bool clear = ok && !moved && !alert && !offset && !quarantine && sj_is_null(delta) &&
               sj_get(pc, "suggested_delta_basis") &&
               sj_is_null(sj_get(pc, "suggested_delta_basis")) &&
               *st_avis_str(ref, "source");
  if (clear && sent && rg > st_avis_num(prev, "reference_generation") &&
      st_avis_num(pos, "fetched_ms") > sent &&
      date(g, "started_at_utc", now) >= sent &&
      recent(st_avis_num(pos, "fetched_ms"), now, 60) && now - sent < 660000)
    add(out, hub, p, "settled", "settled", 12, sent);
  st_avis_sort(out);
}
