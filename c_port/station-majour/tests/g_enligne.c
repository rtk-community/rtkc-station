/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "station/st_enligne.h"
#ifdef ST_ONLINE_TEST
#include "../src/st_enligne.c"
#include "station/st_hub_avis.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
const char *test_key;
static int calls, packages, installs, restarted;
static bool full;
static st_http_req mock;
static st_http_cb cb;
static void *context;
bool __wrap_st_http_request(struct event_base *base, const st_http_req *rq,
                            st_http_cb fn, void *arg) {
  (void)base;
  assert(!cb && !rq->nh && !rq->has_body && st_online_url(rq->url));
  assert(strstr(rq->url, "rtk-community/rtkc-station/"));
  mock = *rq;
  cb = fn;
  context = arg;
  calls++;
  if (rq->sink)
    packages++;
  return true;
}
int __real_statvfs(const char *, struct statvfs *);
int __wrap_statvfs(const char *p, struct statvfs *f) {
  int rc = __real_statvfs(p, f);
  if (full)
    f->f_bavail = 0;
  return rc;
}
static void restart(void *arg) {
  (void)arg;
  restarted++;
}
st_mu_job *__wrap_st_mu_install(struct event_base *base, const char *dir,
                                bool master, const uint8_t *up, size_t n,
                                const char *sha, size_t shan, const char *key,
                                const sj *r, st_mu_cb done, void *arg) {
  (void)base;
  (void)dir;
  (void)master;
  (void)up;
  (void)n;
  (void)sha;
  (void)shan;
  (void)key;
  (void)r;
  installs++;
  done(arg, sj_obj(), nullptr);
  return nullptr;
}
static void reply(const char *body, size_t n, bool ok) {
  assert(cb);
  st_http_result r = {.kind = ST_HTTP_OK, .body_ok = ok, .status = 200};
  if (mock.sink) {
    r.too_large =
        n > mock.limit || !mock.sink(mock.sink_arg, (const uint8_t *)body, n);
  } else
    ge_ds_catn(&r.body, body, n);
  st_http_cb fn = cb;
  cb = nullptr;
  fn(context, &r);
  ge_ds_free(&r.body);
}
static size_t read_file(const char *file, char *text, size_t size);
static void simulation(const char *json, size_t n, const char *arch,
                       const char *archive) {
  const char *list =
      "[{\"tag_name\":\"v3.0.0\",\"draft\":true,\"prerelease\":false},{\"tag_"
      "name\":\"v2.0.0\",\"draft\":false,\"prerelease\":false}]";
  int64_t now = 1767226200000;
  st_online *s = st_online_new(nullptr, ".", restart, nullptr);
  strcpy(s->arch, arch);
  s->container = false;
  for (int k = 0; k < 49; k++)
    st_online_tick(s, false, false, now + k * 3600000LL);
  assert(calls == 0);
  s->next = now;
  for (int k = 0; k <= 2; k++) {
    st_online_tick(s, true, false, now + k * DAY);
    reply(list, strlen(list), true);
    reply(json, n, true);
    assert(!strcmp(s->state, "available") && st_online_important(s));
  }
  assert(packages == 0 && installs == 0);
  const char *sha = str(manifest(s), "sha256");
  assert(!st_online_start(s, "1.9.9", sha, false, now));
  assert(st_online_start(s, "2.0.0", sha, false, now));
  const char *changed =
      "[{\"tag_name\":\"v2.1.0\",\"draft\":false,\"prerelease\":false}]";
  reply(changed, strlen(changed), true);
  assert(!strcmp(s->error, "changed") && !s->install && !s->busy &&
         packages == 0);
  for (int k = 0; k < 2; k++) {
    assert(st_online_start(s, "2.0.0", sha, false, now));
    st_http_result moved = {.status = 302,
                            .location = k ? "http://github.com/x"
                                          : "https://other.invalid/x"};
    st_http_cb fn = cb;
    cb = nullptr;
    fn(context, &moved);
    assert(!strcmp(s->error, "redirect") && !s->install && !s->busy &&
           packages == 0);
  }
  char bytes[8192];
  size_t len = read_file(archive, bytes, sizeof bytes);
  for (int k = 0; k < 5; k++) {
    full = k == 0;
    assert(st_online_start(s, "2.0.0", sha, false, now));
    assert(!st_online_start(s, "2.0.0", sha, false, now));
    reply(list, strlen(list), true);
    reply(json, n, true);
    if (k == 0) {
      assert(!strcmp(s->error, "disk"));
      continue;
    }
    if (k == 1)
      bytes[0] ^= 1;
    reply(bytes, len + (k == 3 ? 1u : 0u), k != 2);
    if (k == 1)
      bytes[0] ^= 1;
    if (k < 4)
      assert(installs == 0 && s->fd < 0 && !s->install && !s->busy);
  }
  assert(installs == 1 && restarted == 1);
  st_online_free(s);
  /* Même version en service après le redémarrage simulé. */
  s = st_online_new(nullptr, ".", restart, nullptr);
  assert(!strcmp(s->state, "failed") && !strcmp(s->error, "rollback"));
  st_online_free(s);
  unlink("online.json");
}
static size_t read_file(const char *file, char *text, size_t size) {
  FILE *f = fopen(file, "rb");
  assert(f);
  size_t n = fread(text, 1, size - 1, f);
  fclose(f);
  if (size != 8192 && n && text[n - 1] == '\n')
    n--;
  text[n] = 0;
  return n;
}
int main(int argc, char **argv) {
  assert(argc == 5);
  char buf[6002], pub[100], other[100];
  size_t n = read_file(argv[1], buf, sizeof buf);
  read_file(argv[2], pub, sizeof pub);
  read_file(argv[3], other, sizeof other);
  sj *r = sj_parse(buf, n);
  sj *m = sj_get_mut(r, "manifest");
  const char *arch = st_avis_str(m, "arch");
  test_key = pub;
  simulation(buf, n, arch, argv[4]);
  assert(st_online_valid(r, pub, arch, "2.0.0"));
  assert(!st_online_valid(r, other, arch, "2.0.0"));
  assert(!st_online_valid(r, pub, "wrong", "2.0.0"));
  assert(!st_online_valid(r, pub, arch, "2.0.1"));
  sj_set(m, "edition", sj_str("master"));
  assert(!st_online_valid(r, pub, arch, "2.0.0"));
  sj_set(m, "edition", sj_str("station"));
  sj_set(m, "severity", sj_str("serious"));
  assert(!st_online_valid(r, pub, arch, "2.0.0"));
  sj_free(r);
  assert(st_online_newer("2.0.1", "2.0.0", false));
  assert(!st_online_newer("2.0.0", "2.0.0", true));
  assert(!st_online_newer("1.0.0", "2.0.0", true));
  assert(!st_online_newer("2.0.1-rc.2", "2.0.0", false));
  assert(st_online_newer("2.0.1-rc.2", "2.0.0", true));
  assert(st_online_newer("2.0.1-rc.2", "2.0.1-rc.1", false));
  assert(st_online_url("https://release-assets.githubusercontent.com/path"));
  assert(!st_online_url("http://github.com/x"));
  assert(!st_online_url("https://github.com.example/x"));
  assert(!st_online_url("https://github.com@example.org/x"));
  puts("Vérification C OK");
}
#endif
