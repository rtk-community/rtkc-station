/* SPDX-License-Identifier: AGPL-3.0-or-later */
static void online_restart(void *ctx) {
  st_api *a = ctx;
  struct timeval t = {2, 0};
  if (!a->upd_exit)
    a->upd_exit = evtimer_new(a->base, upd_exit_cb, a);
  if (!a->upd_exit || evtimer_add(a->upd_exit, &t))
    upd_exit_cb(-1, 0, a);
}
static sj *vigie_maj_offre(st_api *a, sj **etat);
static void online_status(ctx_t *c, st_resp *out) {
  if (need_login(c, out))
    return;
  sj *o = st_online_state(
      c->a->online, st_vigie_get_settings(c->a->vigie)->update_check_daily);
  if (!o) {
    err(out, 500, "online", "état indisponible", true);
    return;
  }
  sj *state = nullptr, *hub = vigie_maj_offre(c->a, &state);
  const char *hv = st_avis_str(hub, "version"),
             *gv = st_avis_str(sj_get(o, "offer"), "version");
  sj_set(o, "prefer_hub",
         sj_bool(*hv && (!*gv || st_online_newer(hv, gv, true))));
  sj_free(hub);
  sj_free(state);
  json_resp(out, 200, o);
  hdr(out, "cache-control", "no-store");
}
static void online_action(ctx_t *c, st_resp *out, bool install) {
  if (need_login(c, out))
    return;
  const char *motif = st_upd_suspension();
  if (install && motif) {
    err(out, 409, "update_suspended", motif, false);
    return;
  }
  if (!json_content_type(c->r)) {
    text_resp(out, 415, "application/json");
    return;
  }
  sj *j = c->r->body_n <= 1024 ? sj_parse(c->r->body, c->r->body_n) : nullptr;
  const st_vigie_settings *p = st_vigie_get_settings(c->a->vigie);
  bool ok = j && j->kind == SJ_OBJ &&
            (!install || !st_sd_maint_busy(c->a->sd)) &&
            st_online_start(c->a->online,
                            install ? st_avis_str(j, "version") : nullptr,
                            st_avis_str(j, "sha256"),
                            !strcmp(p->maj_canal, "essai"), st_now_ms());
  sj_free(j);
  if (!ok) {
    err(out, 409, "online_unavailable",
        "Vérifiez la version et attendez la fin de l’opération en cours.",
        false);
    return;
  }
  json_resp(out, 202, st_online_state(c->a->online, p->update_check_daily));
}
static void online_install(ctx_t *c, st_resp *out) {
  online_action(c, out, true);
}
static void online_check(ctx_t *c, st_resp *out) {
  online_action(c, out, false);
}
