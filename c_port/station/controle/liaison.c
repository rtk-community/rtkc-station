/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../../station-reseau/src/st_hub_run.c"
#include "station/st_appairage.h"

static void retour(void *arg, int status, sj *val, st_call_error *e)
{
    *(int *)arg = e && e->has_http ? (int)e->http : status;
    sj_free(val);
    st_call_error_free(e);
    free(e);
}

static bool reponse(st_hub_link *l, const char *path, int code, const char *texte, bool refuse)
{
    int recu = 0;
    pending *pd = calloc(1, sizeof *pd);
    if (!pd) return false;
    *pd = (pending){l->client, retour, &recu, st_strdup("GET"), st_strdup(path), 0, mono_ms()};
    st_http_result r = {.kind = code < 0 ? ST_HTTP_REQUEST : code >= 300 ? ST_HTTP_STATUS : ST_HTTP_OK,
                        .status = code, .body_ok = true};
    ge_ds_cat(&r.body, texte);
    call_done(pd, &r);
    ge_ds_free(&r.body);
    /* La lecture du signal n'acquitte pas le refus. */
    return recu == code && st_hub_link_401(l) == refuse && st_hub_link_401(l) == refuse;
}

static bool refus_jeton(void)
{
    st_hub_client a = {.origin = "https://hub.example:9443", .token = "fictif"};
    st_hub_client b = {.origin = "https://hub.example:9443", .token = "autre"};
    st_hub_link un = {.client = &a}, deux = {.client = &b}, vide = {0};
    const char *events = "/api/v1/station/events";
    bool ok = !st_hub_link_401(nullptr) && !st_hub_link_401(&vide) && !st_hub_link_401(&un) &&
              reponse(&un, "/api/v1/meta", 401, "{}", false) &&
              reponse(&un, events, 403, "{}", false) && reponse(&un, events, 401, "", true) &&
              !st_hub_link_401(&deux) && reponse(&deux, events, 200, "{}", false) && st_hub_link_401(&un) &&
              reponse(&un, "/api/v1/meta", 200, "{}", true) &&
              reponse(&un, events, -1, "", true) && reponse(&un, events, 429, "{}", true) &&
              reponse(&un, events, 200, "corps invalide", true) && reponse(&un, events, 200, "{}", false) &&
              reponse(&un, events, 401, "{}", true) && reponse(&un, events, 204, "", false);
    st_hub_globals_free();
    return ok;
}

static bool adresse(const char *texte, const char *attendue)
{
    ge_ds url = {0};
    bool ok = st_pair_address(texte, &url);
    bool conforme = attendue ? ok && !strcmp(attendue, url.s) : !ok;
    ge_ds_free(&url);
    return conforme;
}

int main(void)
{
    if (!adresse("hub.test", "https://hub.test:8443") ||
        !adresse("127.0.0.1", "https://127.0.0.1:8443") ||
        !adresse("https://hub.test:443/", "https://hub.test:443") ||
        !adresse("127.0.0.1:9443", "https://127.0.0.1:9443") ||
        !adresse("hub.test:0", nullptr) || !adresse("http://hub.test", nullptr) ||
        !adresse("https://nom@hub.test", nullptr) || !adresse("hub.test/chemin", nullptr)) return 1;
    struct event_base *base = event_base_new();
    if (!base) return 2;
    st_hub_link l = {.metadata_state = "refused", .job = -1};
    l.ev_timer = evtimer_new(base, ev_timer_cb, &l);
    l.tick = evtimer_new(base, tick_cb, &l);
    if (!l.ev_timer || !l.tick) return 2;
    st_hub_cursor next = {.after = 7};
    bool kept = !persist(&l, &next, nullptr) && !l.resync && !strcmp(l.events_state, "error") &&
                !l.cur.after && evtimer_pending(l.ev_timer, nullptr);
    bool retry = st_hub_link_relancer(&l, 1000) && !strcmp(l.metadata_state, "pending") && l.resync;
    bool clock_ok = false;
    l.next_telemetry = 1815000;
    l.has_next_try = true;
    l.next_try_ms = 1802000;
    l.due_set[2] = true;
    l.next_due[2] = 1805000;
    link_clock(&l, 1800000, 0);
    link_clock(&l, 1000, 1000);
    clock_ok = l.next_telemetry == 15000 && l.next_try_ms == 2000 && l.next_due[2] == 5000;
    link_clock(&l, 3602000, 2000);
    clock_ok = clock_ok && l.next_telemetry == 3615000 && l.next_try_ms == 3602000 && l.next_due[2] == 3605000;
    event_free(l.ev_timer);
    event_free(l.tick);
    event_base_free(base);
    printf("Curseur %d / nouvelle déclaration %d / échéances %d\n", (int)kept, (int)retry, (int)clock_ok);
    bool jeton = refus_jeton();
    printf("Refus 401 propre à chaque liaison, levé au succès %d\n", (int)jeton);
    return kept && retry && clock_ok && jeton ? 0 : 1;
}
