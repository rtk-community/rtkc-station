/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Ressources embarquées. Une seule représentation gzip par contenu. */
#include "station/st_ui.h"
#include "station/st_vigie_ui.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

const st_web_file *st_web_find(const char *name, bool vigie)
{
    for (const st_web_file *f = st_web_files; f->name; f++)
        if ((f->mime != nullptr) == vigie && !strcmp(name, f->name)) return f;
    return nullptr;
}

unsigned char *st_web_decode(const st_web_file *file)
{
    /* Taille connue à la construction. Ni la requête ni le pied gzip ne
     * pilotent l'allocation. Le dernier octet sert aux lecteurs de texte. */
    if (!file || !file->original || file->original > 1024 * 1024 || file->size > 2 * 1024 * 1024) return nullptr;
    unsigned char *p = malloc(file->original + 1);
    if (!p) return nullptr;
    z_stream s = {0};
    bool ok = false;
    if (inflateInit2(&s, 15 + 16) == Z_OK) {
        s.next_in = (Bytef *)file->gzip;
        s.avail_in = (uInt)file->size;
        s.next_out = p;
        s.avail_out = (uInt)file->original + 1;
        ok = inflate(&s, Z_FINISH) == Z_STREAM_END && !s.avail_in && s.total_out == file->original;
        inflateEnd(&s);
    }
    if (!ok) {
        free(p);
        return nullptr;
    }
    p[file->original] = 0;
    return p;
}

/* Accès direct historique, en dehors du serveur HTTP. */
const st_ui_file *st_ui_find(const char *name)
{
    static thread_local st_ui_file view;
    const st_web_file *f = st_web_find(name, false);
    if (f && f->name == view.name) return &view;
    free((void *)view.data);
    view = (st_ui_file){0};
    if (!f) return nullptr;
    unsigned char *p = st_web_decode(f);
    if (!p) return nullptr;
    view = (st_ui_file){f->name, p, f->original};
    return &view;
}

static const char *spaces(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

/* RFC 9110, poids de 0 à 1 en millièmes, sans conversion flottante. */
static int weight(const char *s, const char *end)
{
    s = spaces(s);
    if (s == end) return 1000;
    if (*s != ';') return 0;
    s = spaces(s + 1);
    if (end - s < 3 || (*s != 'q' && *s != 'Q') || s[1] != '=' || (s[2] != '0' && s[2] != '1')) return 0;
    int q = (s[2] - '0') * 1000;
    s += 3;
    if (*s == '.') {
        s++;
        for (int mul = 100; mul && *s >= '0' && *s <= '9'; mul /= 10)
            q += (*s++ - '0') * mul;
    }
    return spaces(s) == end && q <= 1000 ? q : 0;
}

/* 1 = gzip, 0 = identité, -1 = aucune représentation acceptable. */
int st_web_encoding(const char *value)
{
    if (!value) return 0;
    int gz = -1, plain = -1, other = -1;
    for (const char *s = spaces(value); *s;) {
        const char *end = s + strcspn(s, ",");
        size_t n = strcspn(s, " \t,;");
        int *q = nullptr;
        if ((n == 4 && !strncasecmp(s, "gzip", n)) || (n == 6 && !strncasecmp(s, "x-gzip", n))) q = &gz;
        if (n == 8 && !strncasecmp(s, "identity", n)) q = &plain;
        if (n == 1 && *s == '*') q = &other;
        if (q) {
            int v = weight(s + n, end);
            if (*q < 0 || v < *q) *q = v;
        }
        s = *end ? spaces(end + 1) : end;
    }
    if (gz < 0) gz = other;
    if (gz > 0 && gz >= plain) return 1;
    return plain == 0 || (plain < 0 && other == 0) ? -1 : 0;
}

/* Comparaison faible d'If-None-Match pour GET et HEAD. Une virgule
 * entre guillemets fait partie de l'étiquette. */
bool st_web_matches(const char *value, const char *tag)
{
    if (!value) return false;
    const char *s = spaces(value);
    if (*s == '*') return !*spaces(s + 1);
    size_t n = strlen(tag);
    bool match = false;
    while (*s) {
        if (*s == ',') {
            s = spaces(s + 1);
            continue;
        }
        if (*s == 'W' && s[1] == '/') s += 2;
        if (*s != '"') return false;
        const char *end = strchr(s + 1, '"');
        if (!end) return false;
        if ((size_t)(end + 1 - s) == n && !memcmp(s, tag, n)) match = true;
        s = spaces(end + 1);
        if (*s && *s != ',') return false;
    }
    return match;
}
