/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Programme de construction exécuté sur l'hôte. Les deux inventaires
 * d'origine restent les seuls à décider des noms et des données servies. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/evp.h>
#include <zlib.h>
#include "st_ui_data.c"
#include "vigie_brut.c"

#define N(a) (sizeof(a) / sizeof((a)[0]))
typedef struct {
    const char *name, *mime;
    const unsigned char *data;
    size_t n, ref;
    char tag[65], gzip_tag[65];
} resource;

static resource files[N(ST_UI_FILES) + N(st_vigie_ui)];
static size_t count;

static void digest(const unsigned char *data, size_t n, char out[65])
{
    unsigned char hash[32];
    unsigned len;
    if (EVP_Digest(data, n, hash, &len, EVP_sha256(), nullptr) != 1 || len != 32) exit(1);
    for (unsigned i = 0; i < len; i++) snprintf(out + 2 * i, 3, "%02x", hash[i]);
}

static void add(const char *name, const char *mime, const unsigned char *data, size_t n)
{
    if (!n || n > 1024 * 1024 || count >= N(files)) {
        fprintf(stderr, "Ressource hors limite : %s\n", name);
        exit(1);
    }
    resource *r = &files[count];
    *r = (resource){.name = name, .mime = mime, .data = data, .n = n, .ref = count};
    for (size_t j = 0; j < count; j++) {
        if (files[j].n == n && !memcmp(data, files[j].data, n)) {
            r->ref = j;
            count++;
            return;
        }
    }
    z_stream s = {0};
    gz_header h = {.time = 0, .os = 255};
    if (deflateInit2(&s, 9, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK ||
        deflateSetHeader(&s, &h) != Z_OK) exit(1);
    size_t cap = deflateBound(&s, n);
    unsigned char *buf = malloc(cap);
    if (!buf) exit(1);
    s.next_in = (Bytef *)data;
    s.avail_in = (uInt)n;
    s.next_out = buf;
    s.avail_out = (uInt)cap;
    if (deflate(&s, Z_FINISH) != Z_STREAM_END) exit(1);
    size_t len = s.total_out;
    if (deflateEnd(&s) != Z_OK) exit(1);
    digest(data, n, r->tag);
    digest(buf, len, r->gzip_tag);
    printf("static const unsigned char z%zu[] = {", count);
    for (size_t i = 0; i < len; i++) printf("%s%u,", i % 24 ? "" : "\n", (unsigned)buf[i]);
    puts("\n};");
    free(buf);
    count++;
}

int main(void)
{
    puts("/* Produit par compacter.c. */\n#include \"station/st_vigie_ui.h\"");
    for (size_t i = 0; ST_UI_FILES[i].name; i++) {
        const st_ui_file *f = &ST_UI_FILES[i];
        add(f->name, nullptr, f->data, f->len);
    }
    for (size_t i = 0; i < st_vigie_ui_n; i++) {
        const vg_fichier *f = &st_vigie_ui[i];
        add(f->nom, f->mime, f->octets, f->taille);
    }
    puts("const st_web_file st_web_files[] = {");
    for (size_t i = 0; i < count; i++) {
        const resource *r = &files[i], *p = &files[r->ref];
        printf(" {\"%s\", ", r->name);
        if (r->mime) printf("\"%s\", ", r->mime);
        else printf("nullptr, ");
        printf("z%zu, sizeof z%zu, %zu, \"\\\"%s\\\"\", \"\\\"%s\\\"\"},\n",
               r->ref, r->ref, r->n, p->tag, p->gzip_tag);
    }
    puts(" {0}\n};");
    /* Le contrôle des licences du paquet lit cette chaîne avec strings. */
    puts("const unsigned char st_web_licenses[] = {");
    for (size_t i = 0; i < sizeof F_BIBLIOTHEQUES_C; i++) printf("%u,", F_BIBLIOTHEQUES_C[i]);
    puts("\n};");
    return fflush(stdout) || ferror(stdout) ? 1 : 0;
}
