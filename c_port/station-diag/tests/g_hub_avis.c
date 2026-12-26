/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_hub.h"
#include "station/st_hub_avis.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef ST_AVIS_TEST
static sj *parse(const char *s) { return sj_parse(s, strlen(s)); }
static const int64_t now = 1767226200000;
static sj *link_hub;
static st_pipeline pipe1 = {.id = "r2"};
static sj *run(size_t n, const char *kind, const char *level, int count) {
  sj *out = sj_arr();
  st_hub_avis(out, link_hub, &pipe1, now, 0, nullptr, 0, false);
  const sj *o = sj_at(out, 0);
  assert(sj_len(out) == n);
  if (n) {
    assert(!strcmp(st_avis_str(o, "kind"), kind));
    assert(!strcmp(st_avis_str(o, "level"), level));
    assert(!strcmp(st_avis_str(o, "chain"), "r2"));
    if (count >= 0)
      assert(st_avis_num(o, "neighbours") == count);
  }
  return out;
}
static void check(const char *k, const char *level, int count) {
  sj_free(run(1, k, level, count));
}
int main(void) {
  link_hub =
      parse("{\"url\":\"https://hub.example\",\"events\":[],\"resources\":{"
            "\"status\":{\"fetched_ms\":1767226200000,\"stale_after_s\":30,"
            "\"body\":{\"state\":\"active\"}},"
            "\"position_check\":{\"fetched_ms\":1767226200000,\"stale_after_"
            "s\":600,\"body\":{"
            "\"reference\":{\"reference_generation\":9},\"methods\":{"
            "\"network\":{\"verdict\":\"moved\","
            "\"identifiable\":true,\"offset_enu_m\":[0.04,0,0],\"observed_at_"
            "utc\":\"2026-01-01T00:09:50Z\"},\"rtk_links\":[]}}}}}");
  sj *res = sj_get_mut(link_hub, "resources"),
     *pc = sj_get_mut(sj_get_mut(res, "position_check"), "body");
  sj *me = sj_get_mut(pc, "methods"), *links = sj_get_mut(me, "rtk_links"),
     *net = sj_get_mut(me, "network");
  sj *events = sj_get_mut(link_hub, "events"),
     *state = sj_get_mut(sj_get_mut(res, "status"), "body");
  sj *l = parse("{\"status\":\"fixed\",\"reference\":\"a\",\"offset_enu_m\":[0."
                "03,0,0],\"observed_at_utc\":\"2026-01-01T00:00:01Z\"}");
  sj_push(links, l);
  check("watch", "warning", 1);
  sj_push(links, sj_clone(l));
  sj_push(links, sj_clone(l));
  check("watch", "warning", 1);
  sj_set(links->a.v[1], "reference", sj_str("b"));
  sj_set(links->a.v[2], "reference", sj_str("c"));
  sj *out = run(1, "moved", "warning", 3);
  assert(st_avis_num(sj_at(out, 0), "measured_at") == now - 599000);
  assert(sj_eq(sj_get(sj_at(out, 0), "enu"), sj_get(net, "offset_enu_m")));
  sj_free(out);
  sj_push(events, parse("{\"type\":\"alert_opened\",\"data\":{\"alert\":"
                        "\"watch:moved:r2\",\"level\":\"critical\"}}"));
  check("moved", "critical", 3);
  sj_set(links->a.v[1], "status", sj_str("float"));
  sj_set(links->a.v[2], "offset_enu_m", parse("[0,0,0]"));
  check("watch", "warning", 1);
  sj_set(l, "status", sj_str("waiting"));
  check("unknown", "unknown", 0);
  sj_set(l, "status", sj_str("fixed"));
  sj_set(l, "observed_at_utc", sj_str("2025-12-31T23:59:59Z"));
  check("unknown", "unknown", 0);
  sj_set(l, "observed_at_utc", sj_str("2026-01-01T00:11:00Z"));
  check("unknown", "unknown", 0);
  sj_set(l, "observed_at_utc", sj_str("2026-01-01T00:09:00Z"));
  sj_set(net, "identifiable", sj_bool(false));
  check("unknown", "unknown", 0);
  sj_set(net, "identifiable", sj_bool(true));
  sj_set(state, "state", sj_str("quarantine"));
  sj_push(events, parse("{\"type\":\"state_changed\",\"data\":{\"to\":"
                        "\"quarantine\",\"reason\":\"moved\"}}"));
  check("quarantine", "critical", -1);
  sj_push(events, parse("{\"type\":\"alert_closed\",\"data\":{\"alert\":"
                        "\"watch:moved:r2\"}}"));
  sj_set(state, "state", sj_str("active"));
  sj_set(net, "verdict", sj_str("ok"));
  sj_push(events, parse("{\"type\":\"reference_changed\",\"data\":{\"source\":"
                        "\"rtcm1005\"}}"));
  sj_free(run(0, "", "", -1));
  sj_set(pc, "suggested_delta_basis", sj_str("network+hub_reference"));
  sj_set(pc, "suggested_delta_enu_m", parse("[0.1,0,0]"));
  assert(st_avis_blocked(pc, nullptr, "r2", nullptr, nullptr, now));
  sj_set(pc, "suggested_delta_basis", sj_str("hub_reference"));
  sj *log = parse("[{\"pipeline\":\"r2\",\"reference_generation\":9}]");
  assert(st_avis_blocked(pc, log, "r2", nullptr, nullptr, now));
  sj_set(sj_get_mut(pc, "reference"), "reference_generation", sj_i64(10));
  assert(!st_avis_blocked(pc, log, "r2", nullptr, nullptr, now));
  sj_set(pc,"ref_frame",sj_str("ETRF2000"));
  assert(!st_avis_blocked(pc,log,"r2","RGF93",nullptr,now));
  assert(!st_avis_different_frame(pc,"RGF93 v2b"));
  assert(!st_avis_different_frame(pc,"ETRS89"));
  assert(st_avis_different_frame(pc,"WGS84"));
  sj_set(pc,"ref_frame",sj_str("WGS84"));
  assert(!st_avis_different_frame(pc,"ITRF2020"));
  sj_set(pc,"suggested_delta_basis",sj_str("network"));
  sj_set(log->a.v[0],"at_utc",sj_str("2026-01-01T00:09:49Z"));
  assert(!st_avis_blocked(pc,log,"r2",nullptr,nullptr,now));
  sj_set(log->a.v[0],"at_utc",sj_str("2026-01-01T00:09:51Z"));
  assert(st_avis_blocked(pc,log,"r2",nullptr,nullptr,now));
  sj_set(l,"status",sj_str("float"));
  sj_set(me,"ppp",parse("{\"status\":\"fixed\",\"offset_enu_m\":[0.1,0,0],\"observed_at_utc\":\"2026-01-01T00:09:50Z\"}"));
  sj_push(events,parse("{\"type\":\"alert_opened\",\"data\":{\"alert\":\"ppp:offset:r2\"}}"));
  check("ppp","warning",0);
  sj_push(events,parse("{\"type\":\"alert_closed\",\"data\":{\"alert\":\"ppp:offset:r2\"}}"));
  sj_free(run(0,"","",-1));
  sj *msg=parse("{\"seq\":40,\"type\":\"operator_message\",\"at\":\"2026-01-01T00:09:50Z\",\"message\":\"OK\"}");
  assert(st_avis_notify(msg,now) && !st_avis_notify(msg,now+86400000));
  sj_push(events,msg);
  sj_set(link_hub,"hub_instance_id",sj_str("ex"));
  sj *seen=sj_obj();
  char k[512];
  assert(st_avis_read_key(k,link_hub,"r1"));
  sj_set(seen,k,sj_i64(40));
  out=sj_arr();
  for(int j=1;j<=2;j++){
    st_pipeline p={.id=j==1?"r1":"r2"};
    assert(st_avis_read_key(k,link_hub,p.id));
    st_hub_avis(out,link_hub,&p,now,0,nullptr,st_avis_num(seen,k),false);
  }
  assert(sj_len(out)==1 && !strcmp(st_avis_str(sj_at(out,0),"chain"),"r2"));
  sj_free(out);
  sj_free(seen);
  sj_free(log);
  sj_free(link_hub);
  sj *saved = parse(
         "[{\"seq\":8,\"type\":\"operator_message\",\"message\":\"Base\"}]"),
     *back = sj_arr();
  st_hub_cursor cur = {"demo", 8}, again = {0};
  assert(!st_hub_save_events("hub-avis-test.json", &cur, saved));
  assert(st_hub_load_events("hub-avis-test.json", &again, &back));
  assert(again.after == 8 && sj_eq(saved, back));
  st_hub_cursor_free(&again);
  sj_free(saved);
  sj_free(back);
  assert(!unlink("hub-avis-test.json"));
  puts("hub avis OK");
}
#endif
