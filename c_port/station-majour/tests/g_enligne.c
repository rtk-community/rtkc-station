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
  if (rq->sink) {
    assert(rq->timeout_s==1800 && rq->idle_s==90);
    packages++;
  }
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
/* Une mise à jour par le Hub utilise « bin/version » sans suffixe.
 * Travailler dans un sous-dossier du répertoire jetable de test_manifestes.py. */
static void reprise_hub(void) {
  char dir[] = "reprise-hub-XXXXXX";
  int cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  assert(cwd >= 0 && mkdtemp(dir) && !chdir(dir));
  assert(!mkdir("bin", 0700) && !mkdir("bin/1.1.0", 0700) && !mkdir("bin/1.2.0", 0700));
  const char *current = "bin/1.1.0/rtkc-station", *partial = "bin/1.2.0/rtkc-station";
  FILE *f = fopen(current, "wx");
  assert(f && fputs("ancien", f) >= 0 && !fclose(f));
  f = fopen(partial, "wx");
  assert(f && fputs("copie", f) >= 0 && !fclose(f));
  assert(!symlink("1.1.0", "bin/current"));
  static const uint8_t bytes[] = "\x7f" "ELF" "programme de test";
  const size_t n = sizeof bytes - 1;
  char digest[65], altered[65], buf[128];
  st_upd_sha256_hex(bytes, n, digest);
  memcpy(altered, digest, sizeof altered);
  altered[63] = digest[63] == '0' ? '1' : '0';
  sj *p = sj_obj();
  assert(p && sj_set(p, "update_id", sj_u64(7)) && sj_set(p, "version", sj_str("1.2.0")) &&
         sj_set(p, "sha256", sj_str(digest)) && sj_set(p, "attempts", sj_u64(0)) &&
         sj_set(p, "confirm_within_s", sj_u64(300)) &&
         sj_set(p, "applied_at_utc", sj_str("2026-01-01T00:00:00+00:00")));
  ge_ds e = {0};
  /* Chaque refus doit conserver les deux programmes et n'écrire aucun marqueur. */
  enum { BAD_HASH, BAD_VERSION, PREVIOUS, CURRENT, FOREIGN, LINK, REFUSALS };
  for (int i = 0; i < REFUSALS; ++i) {
    if (i == BAD_HASH) assert(sj_set(p, "sha256", sj_str(altered)));
    if (i == BAD_VERSION) assert(sj_set(p, "version", sj_str("1.3.0")));
    if (i == PREVIOUS) assert(!symlink("1.2.0", "bin/previous"));
    if (i == CURRENT) assert(!unlink("bin/current") && !symlink("1.2.0", "bin/current"));
    if (i == FOREIGN) assert(!symlink("ailleurs", "bin/1.2.0/autre"));
    if (i == LINK) assert(!rename("bin/1.2.0", "bin/copie") && !symlink("copie", "bin/1.2.0"));
    assert(!st_upd_apply(".", "1.2.0", 5, bytes, n, p, nullptr, nullptr, &e));
    assert(e.len && access("bin/pending.json", F_OK) == -1 && errno == ENOENT);
    ge_ds_free(&e);
    assert(read_file(partial, buf, sizeof buf) == 5 && !strcmp(buf, "copie"));
    assert(read_file(current, buf, sizeof buf) == 6 && !strcmp(buf, "ancien"));
    if (i == BAD_HASH) assert(sj_set(p, "sha256", sj_str(digest)));
    if (i == BAD_VERSION) assert(sj_set(p, "version", sj_str("1.2.0")));
    if (i == PREVIOUS) assert(!unlink("bin/previous"));
    if (i == CURRENT) assert(!unlink("bin/current") && !symlink("1.1.0", "bin/current"));
    if (i == FOREIGN) assert(!unlink("bin/1.2.0/autre"));
    if (i == LINK) assert(!unlink("bin/1.2.0") && !rename("bin/copie", "bin/1.2.0"));
  }
  assert(st_upd_apply(".", "1.2.0", 5, bytes, n, p, nullptr, nullptr, &e));
  assert(readlink("bin/current", buf, sizeof buf) == 5 && !memcmp(buf, "1.2.0", 5));
  assert(readlink("bin/previous", buf, sizeof buf) == 5 && !memcmp(buf, "1.1.0", 5));
  assert(read_file(partial, buf, sizeof buf) == n && !memcmp(buf, bytes, n) && !access(partial, X_OK));
  assert(read_file(current, buf, sizeof buf) == 6 && !strcmp(buf, "ancien"));
  sj *actual = st_upd_read_json("bin/pending.json");
  assert(actual && sj_eq(p, actual));
  sj_free(actual);
  sj_free(p);
  ge_ds_free(&e);
  assert(!fchdir(cwd) && !close(cwd));
  puts("Hub : copie interrompue reprise, six refus vérifiés");
}

static void simulation(const char *json, size_t n, const char *arch,
                       const char *archive) {
  const char *list =
      "[{\"tag_name\":\"v3.0.0\",\"draft\":true,\"prerelease\":false},{\"tag_"
      "name\":\"v2.0.0\",\"draft\":false,\"prerelease\":false}]";
  int64_t now = 1767226200000;
  st_online *s = st_online_new(nullptr, ".", restart, nullptr);
  strcpy(s->arch, arch);
  s->container = false;
  assert(st_online_start(s,nullptr,nullptr,false,now));
  reply("{}",2,false);
  assert(s->search_failed && !s->release);
  st_online_free(s);
  s = st_online_new(nullptr, ".", restart, nullptr);
  assert(s->search_failed && !strcmp(s->state,"failed") && !strcmp(s->error,"network"));
  assert(s->checked == now && !s->release);
  strcpy(s->target,ST_UPD_VERSION);
  s->search_failed=false;
  assert(save(s));
  st_online_free(s);
  s = st_online_new(nullptr, ".", restart, nullptr);
  assert(!strcmp(s->state,"done") && !*s->target);
  assert(mkdir("bin",0700)==0);
  FILE *marker=fopen("bin/pending.json","wx");
  assert(marker && fputs("{}",marker)>=0 && !fclose(marker));
  strcpy(s->target,ST_UPD_VERSION);
  assert(save(s));
  st_online_free(s);
  s=st_online_new(nullptr,".",restart,nullptr);
  strcpy(s->arch,arch);
  s->container=false;
  assert(!strcmp(s->state,"confirming") && *s->target);
  assert(!st_online_start(s,nullptr,nullptr,false,now));
  assert(!unlink("bin/pending.json") && !rmdir("bin"));
  st_online_tick(s,false,false,now);
  assert(!strcmp(s->state,"done") && !*s->target);
  st_online_free(s);
  s = st_online_new(nullptr, ".", restart, nullptr);
  assert(!*s->target && !s->search_failed);
  strcpy(s->arch,arch);
  s->container=false;
  assert(calls == 1);
  calls = 0;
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
  assert(st_online_start(s,nullptr,nullptr,false,now));
  reply(list,strlen(list),true);
  reply("{}",2,true);
  assert(s->search_failed && !strcmp(s->error,"signature") && s->release);
  assert(st_online_start(s,nullptr,nullptr,false,now));
  st_http_result expired = {.timed_out=true};
  st_http_cb pending=cb;
  cb=nullptr;
  pending(context,&expired);
  assert(s->search_failed && !strcmp(s->error,"timeout") && s->release);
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
  assert(!strcmp(s->state, "failed") && !strcmp(s->error, "interrupted"));
  st_online_free(s);
  unlink("online.json");
}
static size_t read_file(const char *file, char *text, size_t size) {
  FILE *f = fopen(file, "rb");
  assert(f);
  size_t n = fread(text, 1, size - 1, f);
  fclose(f);
  if (size < 8192 && n && text[n - 1] == '\n')
    n--;
  text[n] = 0;
  return n;
}
#ifdef ST_REAL_INSTALL
#include <event2/event.h>
/* Le banc PC glibc reçoit le manifeste de la cible musl de même CPU. */
const char *__wrap_st_upd_identity(bool master, char arch[32]) {
  strcpy(arch,"x86_64-musl");
  return master?"master":"station";
}
#endif
int main(int argc, char **argv) {
#ifdef ST_REAL_INSTALL
  if(argc==1){
    puts("RTKC Station " ST_UPD_VERSION);
    return 0;
  }
  if(argc==6){
    char json[6002],pubkey[100],data[65536];
    size_t size=read_file(argv[1],json,sizeof json);
    read_file(argv[2],pubkey,sizeof pubkey);
    test_key=pubkey;
    struct event_base *base=event_base_new();
    st_online *s=st_online_new(base,".",restart,nullptr);
    s->container=false;
    const char *list="[{\"tag_name\":\"v2.0.0\",\"draft\":false,\"prerelease\":false}]";
    if(!strcmp(argv[5],"rollback")){
      assert(s->error && !strcmp(s->error,"rollback"));
    }else{
      for(int pass=0;pass<2;pass++){
        assert(st_online_start(s,pass?"2.0.0":nullptr,pass?str(manifest(s),"sha256"):nullptr,false,st_now_ms()));
        reply(list,strlen(list),true);
        reply(json,size,true);
      }
      size_t count=read_file(argv[4],data,sizeof data);
      reply(data,count,true);
      assert(s->job);
      if(!strcmp(argv[5],"cut")) _exit(70);
      while(!restarted && !s->error) assert(event_base_loop(base,EVLOOP_ONCE)==0);
      if (!strcmp(argv[5],"current") || !strcmp(argv[5],"previous"))
        assert(!restarted && s->error && !strcmp(s->error, "retained"));
      else
        assert(restarted && !s->error);
    }
    st_online_free(s);
    event_base_free(base);
    return 0;
  }
#endif
  assert(argc == 5);
  char buf[6002], pub[100], other[100];
  size_t n = read_file(argv[1], buf, sizeof buf);
  read_file(argv[2], pub, sizeof pub);
  read_file(argv[3], other, sizeof other);
  sj *r = sj_parse(buf, n);
  sj *m = sj_get_mut(r, "manifest");
  const char *arch = st_avis_str(m, "arch");
  test_key = pub;
  reprise_hub();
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
