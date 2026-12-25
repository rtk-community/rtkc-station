/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "station/st_settings.h"
#include "station/st_valid.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char text[] =
    "version = 1\n[station]\nname = \"Base\"\n[api]\nlisten = \"127.0.0.1:22851\"\n"
    "[[pipeline]]\nid = \"A\"\n[[pipeline.input]]\nkind = \"serial\"\ndevice = \"portA\"\nbaud = 115200\n"
    "[[pipeline]]\nid = \"B\"\nenabled = false\n[[pipeline.input]]\nkind = \"serial\"\ndevice = \"portB\"\nbaud = 115200\n";

static void start(void)
{
    FILE *f = fopen("station.toml", "w");
    assert(f && fputs(text, f) >= 0 && !fclose(f));
}

static bool unchanged(void)
{
    FILE *f = fopen("station.toml", "r");
    char b[sizeof(text)];
    assert(f);
    size_t n = fread(b, 1, sizeof(b), f);
    fclose(f);
    return n == sizeof(text) - 1 && !memcmp(b, text, n);
}

static void parse(const char *str, st_change *c)
{
    sj *v = sj_parse(str, strlen(str));
    assert(v && st_change_from_json(v, c));
    sj_free(v);
}

int main(void)
{
    start();
    st_change c[2];
    parse("{\"op\":\"receiver_remove\",\"id\":\"A\"}", &c[0]);
    parse("{\"op\":\"pipeline_enable\",\"id\":\"B\",\"enabled\":true}", &c[1]);
    ge_ds backup = {0}, what = {0}, err = {0};
    int r = st_settings_rewrite_many("station.toml", ST_MODE_PRO, c, 1, nullptr, 0, &backup, &what, &err);
    bool refused = r == -1 && unchanged();
    ge_ds_free(&err);
    ge_ds_free(&backup);
    ge_ds_free(&what);
    start();
    r = st_settings_rewrite_many("station.toml", ST_MODE_PRO, c, 2, nullptr, 0, &backup, &what, &err);
    printf("Retrait %d / passage au second %d %s\n", (int)refused, (int)(r == 0), err.s ? err.s : "");
    st_change_free(&c[0]);
    st_change_free(&c[1]);
    ge_ds_free(&backup);
    ge_ds_free(&what);
    ge_ds_free(&err);
    return refused && r == 0 ? 0 : 1;
}
