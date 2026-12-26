/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "station/st_enligne.h"
#include "../../station/src/st_util.h"
#include "station/st_etats.h"
#include "station/st_hub_avis.h"
#include "station/st_keyrot.h"
#include "station/st_netc.h"
#include "station/st_settings.h"
#include "station/st_update.h"
#include "station/st_version.h"
#include "station/st_vigie.h"
#include <errno.h>
#include <fcntl.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#if defined(ST_ONLINE_TEST)
extern const char *test_key;
#define ST_PUBLICATION test_key
#elif __has_include("cle_publication.h")
#include "cle_publication.h"
#else
/* Compilation directe des cibles de fuzz. */
#define ST_PUBLICATION "ed25519:TLGx94ZQeCJB8BQjmCJmFZVITLA/xBTSfpEp6g6Sc8U="
#endif

#define RELEASES                                                               \
  "https://api.github.com/repos/rtk-community/rtkc-station/"                   \
  "releases?per_page=100"
#define DOWNLOAD                                                               \
  "https://github.com/rtk-community/rtkc-station/releases/download/v"
#define DAY 86400000LL
#define str st_avis_str
#define num st_avis_num
struct st_online {
  struct event_base *base;
  char *dir, arch[32], version[96], target[96], published[64],
      candidate_date[64], previous[96];
  const char *state, *error;
  char saved_error[32];
  sj *release;
  int64_t checked, next, limit;
  bool test, busy, install, container, search_failed;
  unsigned hops;
  int fd;
  size_t size;
  st_mu_job *job;
  st_online_restart restart;
  void *arg;
};
const char *st_online_key(void) { return ST_PUBLICATION; }
static bool valid_hash(const char *s) {
  return strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64;
}
bool st_online_url(const char *url) {
  if (!url || strlen(url) > 8192 || strncmp(url, "https://", 8) ||
      strpbrk(url, "\\\r\n\t "))
    return false;
  static const char *hosts[] = {"api.github.com/", "github.com/",
                                "release-assets.githubusercontent.com/",
                                "objects.githubusercontent.com/",
                                "github-releases.githubusercontent.com/"};
  for (size_t i = 0; i < sizeof hosts / sizeof *hosts; i++)
    if (!strncmp(url + 8, hosts[i], strlen(hosts[i])))
      return true;
  return false;
}
bool st_online_newer(const char *v, const char *running, bool test) {
  st_semver a, b;
  return v && strlen(v) < 96 && st_semver_parse(v, strlen(v), &a) &&
         st_semver_parse(running, strlen(running), &b) &&
         (!a.pre_n || test || b.pre_n) && st_semver_cmp_precedence(&a, &b) > 0;
}
bool st_online_valid(const sj *r, const char *key, const char *arch,
                     const char *version) {
  const sj *m = sj_get(r, "manifest");
  const char *sig = str(r, "signature"), *level = str(m, "severity");
  if (!key || !m || strcmp(str(m, "version"), version) ||
      strcmp(str(m, "arch"), arch) || strcmp(str(m, "edition"), "station") ||
      (strcmp(level, "normal") && strcmp(level, "security") &&
       strcmp(level, "serious")) ||
      !valid_hash(str(m, "sha256")) || !valid_hash(str(m, "archive_sha256")) ||
      num(m, "size") <= 0 || num(m, "size") > (int64_t)ST_MU_MAX_BYTES ||
      num(m, "archive_size") <= 0 ||
      num(m, "archive_size") > (int64_t)ST_MU_MAX_BYTES)
    return false;
  const sj *notes = sj_get(m, "notes");
  for (size_t j = 0; j < 2; j++) {
    const sj *lines = sj_get(notes, j ? "fr" : "en");
    if (!lines || lines->kind != SJ_ARR || !sj_len(lines) || sj_len(lines) > 3)
      return false;
    for (size_t i = 0; i < sj_len(lines); i++) {
      const sj *l = sj_at(lines, i);
      if (l->kind != SJ_STR || !l->s.n || l->s.n != strlen(l->s.p) ||
          strpbrk(l->s.p, "\r\n"))
        return false;
    }
  }
  return st_update_verify(key, strlen(key), m, sig, strlen(sig));
}
static const sj *manifest(const st_online *s) {
  return sj_get(s->release, "manifest");
}
static void clean(st_online *s) {
  if (s->fd >= 0)
    close(s->fd);
  s->fd = -1;
  s->size = 0;
}
static bool save(st_online *s) {
  sj *j = sj_obj();
  sj_set(j, "checked", sj_i64(s->checked));
  /* Une coupure en pleine recherche ne constitue pas un contrôle réussi. */
  if (s->search_failed || !strcmp(s->state, "checking"))
    sj_set(j, "search_error", sj_str(s->error ? s->error : "interrupted"));
  sj_set(j, "next", sj_i64(s->next));
  sj_set(j, "limit", sj_i64(s->limit));
  sj_set(j, "previous", sj_str(s->previous));
  sj_set(j, "target", sj_str(s->target));
  sj_set(j, "published", sj_str(s->published));
  if (s->release)
    sj_set(j, "release", sj_clone(s->release));
  ge_ds b = {0};
  sj_write(&b, j);
  sj_free(j);
  int dir = open(s->dir, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
  bool ok = false;
  if (dir >= 0) {
    /* La Station est seule à écrire cet état. Reprendre après une coupure. */
    (void)unlinkat(dir, ".online.tmp", 0);
    int fd = openat(dir, ".online.tmp",
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd >= 0) {
      ok = b.len && !b.oom && write(fd, b.s, b.len) == (ssize_t)b.len &&
           fsync(fd) == 0 &&
           renameat(dir, ".online.tmp", dir, "online.json") == 0 &&
           fsync(dir) == 0;
      close(fd);
      if (!ok)
        unlinkat(dir, ".online.tmp", 0);
    }
    close(dir);
  }
  ge_ds_free(&b);
  return ok;
}
static bool pending_absent(const char *dir) {
  ge_ds file = {0};
  st_ds_printf(&file, "%s/bin/pending.json", dir);
  struct stat st;
  bool absent = !file.oom && file.s && lstat(file.s, &st) < 0 && errno == ENOENT;
  ge_ds_free(&file);
  return absent;
}
st_online *st_online_new(struct event_base *base, const char *dir,
                         st_online_restart restart, void *arg) {
  st_online *s = calloc(1, sizeof *s);
  if (!s)
    return nullptr;
  s->dir = st_strdup(dir);
  if (!s->dir) {
    free(s);
    return nullptr;
  }
  s->base = base;
  s->restart = restart;
  s->arg = arg;
  s->fd = -1;
  st_upd_identity(false, s->arch);
  s->container =
      !access("/.dockerenv", F_OK) || !access("/run/.containerenv", F_OK);
  ge_ds file = {0};
  st_ds_printf(&file, "%s/online.json", dir);
  sj *j = file.s ? st_upd_read_json(file.s) : nullptr;
  ge_ds_free(&file);
  const sj *r = sj_get(j, "release");
  const char *ver = str(sj_get(r, "manifest"), "version");
  if (st_online_valid(r, ST_PUBLICATION, s->arch, ver) &&
      st_online_newer(ver, ST_UPD_VERSION, true))
    s->release = sj_clone(r);
  s->checked = num(j, "checked");
  s->next = num(j, "next");
  s->limit = num(j, "limit");
  snprintf(s->published, sizeof s->published, "%s", str(j, "published"));
  snprintf(s->previous, sizeof s->previous, "%s", str(j, "previous"));
  snprintf(s->target, sizeof s->target, "%s", str(j, "target"));
  snprintf(s->saved_error, sizeof s->saved_error, "%s", str(j, "search_error"));
  sj_free(j);
  s->state = s->release ? "available" : "idle";
  if (*s->saved_error && !*s->target) {
    s->state = "failed";
    s->search_failed = true;
    s->error = s->saved_error;
  }
  if (*s->target) {
    if (!strcmp(s->target, ST_UPD_VERSION)) {
      if (pending_absent(dir)) {
        s->state = "done";
        *s->target = 0;
        save(s);
      } else {
        s->state = "confirming";
      }
    } else {
      s->state = "failed";
      sj *state = st_mu_state(dir, false);
      const char *rolled = str(sj_get(state, "rollback"), "version");
      size_t len = strlen(s->target);
      s->error = !strncmp(rolled,s->target,len) && rolled[len]=='-' ?
                     "rollback" : "interrupted";
      sj_free(state);
      *s->target = 0;
      save(s);
    }
  }
  return s;
}
void st_online_free(st_online *s) {
  if (!s)
    return;
  if (s->job)
    st_mu_abandon(s->job);
  if (s->install)
    st_write_permit_release();
  clean(s);
  free(s->dir);
  sj_free(s->release);
  free(s);
}
static void fail(st_online *s, const char *why) {
  clean(s);
  s->state = "failed";
  s->search_failed = !s->install;
  s->error = why;
  s->busy = false;
  if (s->install) {
    st_write_permit_release();
    s->install = false;
  }
  *s->target = 0;
  save(s);
}
static bool sink(void *arg, const uint8_t *p, size_t n) {
  st_online *s = arg;
  while (n) {
    ssize_t k = write(s->fd, p, n);
    if (k < 0 && errno == EINTR)
      continue;
    if (k <= 0)
      return false;
    p += (size_t)k;
    s->size += (size_t)k;
    n -= (size_t)k;
  }
  return true;
}
static void received(void *arg, st_http_result *r);
static void get(st_online *s, const char *url) {
  if (!st_online_url(url) || s->hops++ >= 6) {
    fail(s, "redirect");
    return;
  }
  bool package = !strcmp(s->state, "downloading");
  st_http_req req = {.method = "GET",
                     .url = url,
                     .timeout_s = package ? 1800 : 30,
                     .idle_s = package ? 90 : 0,
                     .limit = package ? (size_t)num(manifest(s), "archive_size")
                              : *s->version ? 6000
                                            : 4 * 1024 * 1024,
                     .sink = package ? sink : nullptr,
                     .sink_arg = s};
  if (!st_http_request(s->base, &req, received, s))
    fail(s, "network");
}
static void installed(void *arg, sj *v, const char *e) {
  st_online *s = arg;
  s->job = nullptr;
  if (!v) {
    fail(s, e && !strcmp(e, "version encore utilisée") ? "retained" : "trial");
    return;
  }
  sj_free(v);
  s->state = "restarting";
  s->restart(s->arg);
}
static void apply(st_online *s) {
  const sj *m = manifest(s);
  if (!s->size || s->size != (size_t)num(m, "archive_size") || fsync(s->fd)) {
    fail(s, "size");
    return;
  }
  void *p = mmap(nullptr, s->size, PROT_READ, MAP_PRIVATE, s->fd, 0);
  if (p == MAP_FAILED) {
    fail(s, "disk");
    return;
  }
  size_t len = s->size;
  char sha[65];
  st_upd_sha256_hex(p, len, sha);
  if (strcmp(sha, str(m, "archive_sha256"))) {
    munmap(p, len);
    fail(s, "signature");
    return;
  }
  snprintf(s->previous, sizeof s->previous, "%s", ST_UPD_VERSION);
  snprintf(s->target, sizeof s->target, "%s", s->version);
  if (!save(s)) {
    munmap(p, len);
    fail(s, "disk");
    return;
  }
  s->state = "trying";
  s->job = st_mu_install(s->base, s->dir, false, p, len, sha, 64,
                         ST_PUBLICATION, s->release, installed, s);
  munmap(p, len);
  clean(s);
}
static void download(st_online *s) {
  const sj *m = manifest(s);
  struct statvfs f;
  if (statvfs(s->dir, &f) || !f.f_frsize ||
      f.f_bavail <
          (uint64_t)(num(m, "archive_size") + 2 * num(m, "size") + 1048576) /
                  f.f_frsize +
              1) {
    fail(s, "disk");
    return;
  }
  ge_ds tmp = {0};
  st_ds_printf(&tmp, "%s/.paquet-XXXXXX", s->dir);
  s->fd = tmp.s ? mkstemp(tmp.s) : -1;
  bool ok =
      s->fd >= 0 && !unlink(tmp.s) && fcntl(s->fd, F_SETFD, FD_CLOEXEC) == 0;
  ge_ds_free(&tmp);
  if (!ok) {
    fail(s, "disk");
    return;
  }
  const char *cpu =
      !strcmp(s->arch, "armv7-musl")     ? "armv7-unknown-linux-musleabihf"
      : !strcmp(s->arch, "aarch64-musl") ? "aarch64-unknown-linux-musl"
                                         : "x86_64-unknown-linux-musl";
  char url[512];
  snprintf(url, sizeof url, DOWNLOAD "%s/rtkc-station-c-%s-%s.tar.gz",
           s->version, s->version, cpu);
  s->state = "downloading";
  s->hops = 0;
  get(s, url);
}
static void received(void *arg, st_http_result *r) {
  st_online *s = arg;
  if (r->timed_out) {
    fail(s, "timeout");
    return;
  }
  if (r->status >= 300 && r->status < 400) {
    get(s, r->location);
    return;
  }
  if (r->status == 429 || r->status == 403 || r->has_retry_after) {
    uint64_t delay = r->has_retry_after ? r->retry_after : 3600;
    s->limit = st_now_ms() + (int64_t)(delay > 604800 ? 604800 : delay) * 1000;
    fail(s, "rate");
    return;
  }
  if (r->kind != ST_HTTP_OK || r->status != 200 || !r->body_ok ||
      r->too_large) {
    fail(s, r->too_large ? "size" : "network");
    return;
  }
  if (!strcmp(s->state, "downloading")) {
    s->state = "verifying";
    apply(s);
    return;
  }
  sj *j = sj_parse(r->body.s, r->body.len);
  if (!*s->version) {
    if (!j || j->kind != SJ_ARR) {
      sj_free(j);
      fail(s, "network");
      return;
    }
    const char *best = ST_UPD_VERSION, *published = "";
    for (size_t i = 0; i < sj_len(j); i++) {
      const sj *row = sj_at(j, i);
      bool draft, pre;
      const char *tag = str(row, "tag_name");
      if (!sj_as_bool(sj_get(row, "draft"), &draft) || draft || *tag != 'v' ||
          !sj_as_bool(sj_get(row, "prerelease"), &pre))
        continue;
      if (pre && !s->test && !strstr(ST_UPD_VERSION, "-rc."))
        continue;
      if (st_online_newer(tag + 1, ST_UPD_VERSION, s->test) &&
          st_online_newer(tag + 1, best, true)) {
        best = tag + 1;
        published = str(row, "published_at");
      }
    }
    if (!strcmp(best, ST_UPD_VERSION)) {
      sj_free(j);
      s->busy = false;
      if (s->install) {
        fail(s, "changed");
        return;
      }
      sj_free(s->release);
      s->release = nullptr;
      s->state = "idle";
      save(s);
      return;
    }
    if (s->install && strcmp(best, str(manifest(s), "version"))) {
      sj_free(j);
      fail(s, "changed");
      return;
    }
    snprintf(s->version, sizeof s->version, "%s", best);
    snprintf(s->candidate_date, sizeof s->candidate_date, "%s", published);
    sj_free(j);
    char url[384];
    snprintf(url, sizeof url, DOWNLOAD "%s/rtkc-station-%s.manifest.json",
             s->version, s->arch);
    s->hops = 0;
    get(s, url);
    return;
  }
  if (!st_online_valid(j, ST_PUBLICATION, s->arch, s->version)) {
    sj_free(j);
    fail(s, "signature");
    return;
  }
  if (s->install) {
    bool same = sj_eq(j, s->release);
    sj_free(j);
    if (!same) {
      fail(s, "changed");
      return;
    }
    download(s);
    return;
  }
  snprintf(s->published, sizeof s->published, "%s", s->candidate_date);
  sj_free(s->release);
  s->release = j;
  s->state = "available";
  s->busy = false;
  save(s);
}
bool st_online_start(st_online *s, const char *version, const char *sha,
                     bool test, int64_t now) {
  if (!s || s->busy || s->container || s->limit > now ||
      !strcmp(s->state, "confirming") || !strstr(s->arch, "-musl"))
    return false;
  if (version) {
    if (!s->release || strcmp(version, str(manifest(s), "version")) || !sha ||
        strcmp(sha, str(manifest(s), "sha256")) ||
        !st_online_newer(version, ST_UPD_VERSION, test) ||
        !st_write_permit_acquire())
      return false;
    s->install = true;
  }
  s->checked = now;
  if (!s->next || now >= s->next)
    s->next = now + DAY;
  s->test = test;
  s->busy = true;
  s->state = "checking";
  s->search_failed = false;
  s->error = nullptr;
  s->hops = 0;
  *s->version = 0;
  save(s);
  get(s, RELEASES);
  return true;
}
void st_online_tick(st_online *s, bool daily, bool test, int64_t now) {
  if (!s || s->container || s->busy || !strstr(s->arch, "-musl"))
    return;
  if (!strcmp(s->state, "confirming")) {
    sj *h = st_vigie_maj_history(s->dir, 5);
    const sj *head = sj_at(sj_get(h, "entries"), 0);
    if (pending_absent(s->dir) || (!strcmp(str(head, "kind"), "installed") &&
        !strcmp(str(head, "version"), s->target))) {
      s->state = "done";
      *s->target = 0;
      save(s);
    }
    sj_free(h);
    return;
  }
  if (s->release &&
      !st_online_newer(str(manifest(s), "version"), ST_UPD_VERSION, test)) {
    sj_free(s->release);
    s->release = nullptr;
    s->state = "idle";
    save(s);
  }
  if (!daily)
    return;
  if (!s->next) {
    uint32_t shift = 0;
    if (RAND_bytes((unsigned char *)&shift, sizeof shift) != 1)
      return;
    s->next = now + 1 + (int64_t)shift % DAY;
    save(s);
  }
  if (now >= s->next && now >= s->limit)
    (void)st_online_start(s, nullptr, nullptr, test, now);
}
sj *st_online_state(st_online *s, bool daily) {
  sj *o = sj_obj();
  if (!s) {
    sj_free(o);
    return nullptr;
  }
  sj_set(o, "previous", sj_str(s->previous));
  sj_set(o, "state", sj_str(s->state));
  sj_set(o, "daily", sj_bool(daily));
  sj_set(o, "checked_ms", sj_i64(s->checked));
  sj_set(o, "container", sj_bool(s->container));
  sj_set(o, "supported", sj_bool(strstr(s->arch, "-musl") != nullptr));
  sj_set(o, "search_failed", sj_bool(s->search_failed));
  sj_set(o, "error", s->error ? sj_str(s->error) : sj_null());
  sj_set(o, "offer", s->release ? sj_clone(manifest(s)) : sj_null());
  sj_set(o, "published_at", sj_str(s->published));
  return o;
}
const char *st_online_important(const st_online *s) {
  return s && s->release && strcmp(str(manifest(s), "severity"), "normal")
             ? str(manifest(s), "version")
             : nullptr;
}
void st_online_notice(st_online *s, sj *status) {
  if (!s || !s->release || s->container)
    return;
  sj *list = sj_get_mut(status, "hub_notices");
  if (!list) {
    sj_set(status, "hub_notices", sj_arr());
    list = sj_get_mut(status, "hub_notices");
  }
  bool red = st_online_important(s) != nullptr;
  sj *o = sj_clone(manifest(s));
  sj_set(o, "level", sj_str(red ? "critical" : "update"));
  sj_set(o, "rank", sj_i64(red ? 4 : 9));
  sj_set(o, "since", sj_i64(s->checked));
  sj_set(o, "kind", sj_str("update"));
  sj_push(list, o);
  st_avis_sort(list);
}
