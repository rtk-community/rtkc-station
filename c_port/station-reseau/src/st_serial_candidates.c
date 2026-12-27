/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Même inventaire pour l’interface et l’écoute. Ne jamais ouvrir un port
 * pour savoir s'il existe, s'il est une console ou s'il a un alias. */
#define _XOPEN_SOURCE 700
#include "station/st_hotplug.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../station/src/st_util.h"

static const char *leaf(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static const char *sys_dir(void)
{
    const char *p = getenv("STATION_SYS_DIR");
    return p ? p : "/sys";
}

static bool active(const char *list, const char *name)
{
    const size_t n = strlen(name);
    static const char blank[] = " \t\r\n";
    for (const char *p = list; p && *p;) {
        p += strspn(p, blank);
        size_t k = strcspn(p, blank);
        if (k == n && !memcmp(p, name, n)) return true;
        p += k;
    }
    return false;
}

static bool allowed_name(const char *name, const char *consoles)
{
    if (!strncmp(name, "rfcomm", 6) || !strcmp(name, "console") || active(consoles, name)) return false;
    bool uart = !strncmp(name, "ttyS", 4) && name[4] >= '0' && name[4] <= '9';
    if ((uart || !strncmp(name, "ttyAMA", 6)) && (!consoles || !consoles[strspn(consoles, " \t\r\n")])) return false;
    char path[PATH_MAX], link[PATH_MAX];
    if (uart) {
        int n = snprintf(path, sizeof path, "%s/class/tty/%s/type", sys_dir(), name);
        if (n < 0 || (size_t)n >= sizeof path) return false;
        char *type = st_read_small(path, 64, nullptr);
        unsigned value = 0;
        bool present = type && sscanf(type, "%u", &value) == 1 && value;
        free(type);
        if (!present) return false;
    }
    int n = snprintf(path, sizeof path, "%s/class/tty/%s/device/driver", sys_dir(), name);
    if (n < 0 || (size_t)n >= sizeof path) return false;
    ssize_t k = readlink(path, link, sizeof link - 1);
    if (k < 0) return errno == ENOENT || errno == ENOTDIR || errno == EINVAL;
    if ((size_t)k >= sizeof link - 1) return false;
    link[k] = 0;
    const char *driver = leaf(link);
    return strcmp(driver, "option") && strcmp(driver, "option1") &&
           strcmp(driver, "qcserial") && strcmp(driver, "sierra");
}

static char *active_consoles(void)
{
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/class/tty/console/active", sys_dir());
    return n >= 0 && (size_t)n < sizeof path ? st_read_small(path, 4096, nullptr) : nullptr;
}

/* Le nom d’un lien ne prouve rien. Examiner sa cible et aussi le nom
 * intermédiaire, par exemple un lien by-id vers un ttyAMA de la console. */
static bool allowed(const char *path, const char *target, const char *consoles)
{
    if (!allowed_name(leaf(target), consoles)) return false;
    if (!strcmp(path, target)) return true;
    if (!allowed_name(leaf(path), consoles)) return false;
    char link[PATH_MAX];
    ssize_t len = readlink(path, link, sizeof link - 1);
    if (len < 0) return errno == EINVAL;
    if ((size_t)len >= sizeof link - 1) return false;
    link[len] = 0;
    return allowed_name(leaf(link), consoles);
}

bool st_serial_current(const st_serial_entry *e)
{
    struct stat st;
    char target[PATH_MAX];
    if (!realpath(e->path, target) || strcmp(e->target, target) ||
        stat(target, &st) || !S_ISCHR(st.st_mode) ||
        st.st_dev != e->fs || st.st_ino != e->ino || st.st_rdev != e->device) return false;
    char *consoles = active_consoles();
    bool ok = allowed(e->path, target, consoles);
    free(consoles);
    return ok;
}

static bool tty_name(const char *s)
{
    static const char *const names[] = {"ttyACM", "ttyUSB", "ttyAMA", "ttyGNSS", "ttyGPS"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strncmp(s, names[i], strlen(names[i]))) return true;
    return !strncmp(s, "ttyS", 4) && s[4] >= '0' && s[4] <= '9';
}

static int order(const void *a, const void *b)
{
    const st_serial_entry *x = a, *y = b;
    if (x->link != y->link) return x->link ? -1 : 1;
    return strcmp(x->path, y->path);
}

static void clear_entry(st_serial_entry *e)
{
    free(e->path);
    free(e->target);
    free(e->label);
}

void st_serial_entries_free(st_serial_entry *entries, size_t count)
{
    for (size_t k = 0; k < count; ++k) clear_entry(&entries[k]);
    free(entries);
}

typedef struct {
    st_serial_entry *v;
    size_t n;
} ports;

static bool examine(ports *list, const char *dir, bool stable, const char *consoles)
{
    DIR *d = opendir(dir);
    if (!d) return errno == ENOENT || errno == ENOTDIR;
    bool ok = true;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(d);
        if (!entry) {
            ok = !errno;
            break;
        }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || (!stable && !tty_name(name))) continue;
        char path[PATH_MAX], target[PATH_MAX];
        int n = snprintf(path, sizeof path, "%s%s%s", dir, dir[0] && dir[strlen(dir)-1] == '/' ? "" : "/", name);
        struct stat st;
        if (n < 0 || (size_t)n >= sizeof path) {
            ok = false;
            break;
        }
        if (!realpath(path, target) || stat(target, &st) || !S_ISCHR(st.st_mode) || !allowed(path, target, consoles))
            continue;
        st_serial_entry e = {.path = st_strdup(path), .label = st_strdup(name), .target = st_strdup(target),
                             .device = st.st_rdev, .fs = st.st_dev, .ino = st.st_ino, .link = stable};
        st_serial_entry *v = e.path && e.label && e.target ? realloc(list->v, (list->n + 1) * sizeof e) : nullptr;
        if (!v) {
            clear_entry(&e);
            ok = false;
            break;
        }
        list->v = v;
        list->v[list->n++] = e;
    }
    closedir(d);
    return ok;
}

static bool stable_dir(ports *list, const char *dev, const char *env, const char *sub, const char *consoles)
{
    char path[PATH_MAX];
    const char *dir = getenv(env);
    if (!dir) {
        int n = snprintf(path, sizeof path, "%s/serial/%s", dev, sub);
        if (n < 0 || (size_t)n >= sizeof path) return false;
        dir = path;
    }
    return examine(list, dir, true, consoles);
}

bool st_serial_collect(bool all, st_serial_entry **entries, size_t *count)
{
    *entries = nullptr;
    *count = 0;
    const char *dev = getenv("STATION_DEV_DIR");
    /* Un banc isolé qui ne fournit que ses liens by-id ne doit jamais
     * déclencher l'exploration du /dev de la machine d'essai. */
    if (!dev && getenv("STATION_SERIAL_BY_ID")) all = false;
    if (!dev) dev = "/dev";
    char *consoles = active_consoles();
    ports list = {0}, paths = {0};
    bool ok = stable_dir(&list, dev, "STATION_SERIAL_BY_ID", "by-id", consoles);
    if (ok && all) ok = examine(&list, dev, false, consoles) &&
                        stable_dir(&paths, dev, "STATION_SERIAL_BY_PATH", "by-path", consoles);
    free(consoles);
    if (!ok) {
        st_serial_entries_free(list.v, list.n);
        st_serial_entries_free(paths.v, paths.n);
        return false;
    }
    if (list.n) qsort(list.v, list.n, sizeof *list.v, order);
    if (paths.n) qsort(paths.v, paths.n, sizeof *paths.v, order);
    size_t used = 0;
    for (size_t k = 0; k < list.n; ++k) {
        st_serial_entry *e = &list.v[k];
        bool seen = false;
        for (size_t j = 0; j < used && !seen; ++j) seen = list.v[j].device == e->device;
        if (seen) {
            clear_entry(e);
            continue;
        }
        /* Seuls les terminaux admis, sans nom by-id, peuvent prendre un
         * alias by-path. Un autre périphérique by-path n’est pas candidat. */
        for (size_t j = 0; !e->link && j < paths.n; ++j) {
            if (paths.v[j].device != e->device) continue;
            st_serial_entry raw = *e;
            *e = paths.v[j];
            paths.v[j] = raw;
            break;
        }
        list.v[used++] = *e;
    }
    st_serial_entries_free(paths.v, paths.n);
    if (used) qsort(list.v, used, sizeof *list.v, order);
    *entries = list.v;
    *count = used;
    return true;
}

sj *st_serial_candidates(void)
{
    st_serial_entry *entries;
    size_t count;
    if (!st_serial_collect(true, &entries, &count)) return nullptr;
    sj *out = sj_arr();
    for (size_t k = 0; out && k < count; ++k) {
        st_serial_entry *e = &entries[k];
        sj *o = sj_obj();
        bool ok = o && sj_set(o, "path", sj_str(e->path)) && sj_set(o, "label", sj_str(e->label)) &&
                  sj_set(o, "device", e->link ? sj_str(e->target) : sj_null());
        if (!ok) sj_free(o);
        if (!ok || !sj_push(out, o)) {
            sj_free(out);
            out = nullptr;
        }
    }
    st_serial_entries_free(entries, count);
    return out;
}
