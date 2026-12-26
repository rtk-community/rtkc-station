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

int main(void)
{
    start();
    FILE *f = fopen("portA", "w");
    assert(f && !fclose(f) && !symlink("portA", "alias"));
    st_config cfg;
    ge_ds err = {0}, backup = {0}, what = {0};
    assert(st_config_parse(text, strlen(text), &cfg));
    assert(st_config_validate(&cfg, ST_MODE_PRO, &err) == ST_VALID_OK);
    char **second = &cfg.pipelines[1].inputs[0].device, *old = *second;
    *second = "alias";
    bool alias = st_config_validate(&cfg, ST_MODE_PRO, &err) == ST_VALID_OK;
    assert(st_serial_conflict(nullptr,&cfg,&err));
    ge_ds_free(&err);
    st_config next;
    assert(st_config_parse(text,strlen(text),&next));
    char *was=next.pipelines[1].inputs[0].device;
    next.pipelines[1].inputs[0].device="alias";
    assert(!st_serial_conflict(&cfg,&next,&err));
    next.pipelines[1].enabled=true;
    assert(st_serial_conflict(&cfg,&next,&err));
    ge_ds_free(&err);
    next.pipelines[0].enabled=false;
    assert(!st_serial_conflict(&cfg,&next,&err));
    next.pipelines[1].inputs[0].device=was;
    st_config_free(&next);
    *second = old;
    ge_ds_free(&err);
    st_output out = {.kind = ST_OUT_SERIAL, .device = "alias"};
    st_pipeline *p = &cfg.pipelines[0];
    st_output *saved = p->outputs;
    p->outputs = &out;
    p->n_outputs = 1;
    bool reverse = st_config_validate(&cfg, ST_MODE_PRO, &err) == ST_VALID_OK &&
                   st_serial_conflict(nullptr, &cfg, &err);
    p->outputs = saved;
    p->n_outputs = 0;
    st_config_free(&cfg);
    ge_ds_free(&err);
    st_settings_extra x = {.kind = ST_VX_INPUT_SET, .pipeline = "B", .device = "portA"};
    int r = st_settings_rewrite_many("station.toml", ST_MODE_PRO, nullptr, 0, &x, 1, &backup, &what, &err);
    bool refused = r == -1 && unchanged();
    ge_ds_free(&err);
    ge_ds_free(&backup);
    ge_ds_free(&what);
    char legacy[sizeof text];
    memcpy(legacy, text, sizeof text);
    memcpy(strstr(legacy, "portB"), "portA", 5);
    f = fopen("station.toml", "w");
    assert(f && fputs(legacy, f) >= 0 && !fclose(f));
    assert(st_config_parse(legacy, strlen(legacy), &cfg));
    assert(st_config_validate(&cfg, ST_MODE_PRO, &err) == ST_VALID_OK);
    assert(st_serial_conflict(nullptr, &cfg, &err));
    st_config_free(&cfg);
    ge_ds_free(&err);
    x = (st_settings_extra){.kind = ST_VX_STATION_ID_SET, .pipeline = "A", .station_id = 42};
    assert(st_settings_rewrite_many("station.toml", ST_MODE_PRO, nullptr, 0, &x, 1, &backup, &what, &err) == 0);
    printf("Ports %d %d %d\n", (int)alias, (int)reverse, (int)refused);
    ge_ds_free(&err);
    ge_ds_free(&backup);
    ge_ds_free(&what);
    return alias && reverse && refused ? 0 : 1;
}
