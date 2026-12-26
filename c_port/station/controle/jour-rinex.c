/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Du tampon MSM7 à la lecture de l'archive comprimée et de son inventaire. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gnss_codec/gc_frame.h"
#include "station/st_records.h"
#include "station/st_rinex.h"
#include "station/st_rinex_controle.h"

static void spool(int64_t start, size_t count)
{
    FILE *f = fopen("tampon/test.rtcm", "wb");
    assert(f);
    ge_obs_signal obs = {.sig = gc_signal_new(1, 'C'), .has_code = true, .code = 21000000,
                         .has_cnr = true, .cnr = 48};
    ge_sat_obs sat = {.sat = gc_sat_new(GC_GPS, 5), .signals = &obs, .n_signals = 1};
    ge_epoch_obs ep = {.sats = &sat, .n_sats = 1, .station_id = 7};
    for (size_t i = 0; i < count; ++i) {
        /* Douze secondes après minuit UTC, il est 00:00:30 GPS en 2024. */
        ep.t = ge_epoch_from_unix_utc((double)start + 12 + 30 * (double)i, nullptr);
        ge_payloads pl = {0};
        assert(ge_encode_msm7(&ep, 7, &pl) == GC_OK && pl.n == 1);
        uint8_t bytes[1100];
        size_t n;
        assert(gc_encode_frame(pl.items->data, pl.items->len, bytes, sizeof bytes, &n) == GC_OK);
        assert(fwrite(bytes, 1, n, f) == n);
        ge_payloads_free(&pl);
    }
    assert(!fclose(f));
}

static const sj *first_file(const sj *list)
{
    const sj *record = sj_at(sj_get(list, "recordings"), 0);
    const sj *day = sj_at(sj_get(record, "days"), 0);
    return sj_at(sj_get(day, "files"), 0);
}

static void check(int64_t start, size_t count, bool ready)
{
    spool(start, count);
    ge_nav_store nav;
    ge_nav_store_new(&nav);
    st_rinex_settings c = {.dir = "obs", .marker = "TEST00FRA", .version = 3.04, .period = ST_RINEX_DAILY,
                           .interval_s = 30, .gzip = true, .keep_days = 30};
    ge_ds err = {0}, day = {0}, files[2] = {0};
    uint64_t size = 0;
    int r = st_rinex_write_period_spool(&c, "tampon/test.rtcm", start, &nav, &size, &err);
    if (r || !size) fprintf(stderr, "Publication RINEX (%d) : %s\n", r, err.s ? err.s : "aucune observation");
    assert(!r && size);
    ge_nav_store_free(&nav);
    size_t n;
    st_rinex_published_files(&c, start, false, &day, files, &n);
    assert(n == 1 && strstr(files[0].s, "_01D_30S_MO.rnx.gz"));
    ge_ds text = {0};
    assert(st_records_check_text(AT_FDCWD, files[0].s, &text, &err) == ST_REC_OK);
    ge_obs_report report = {0};
    const char *name = strrchr(files[0].s, '/') + 1;
    assert(st_rinex_controle(name, text.s, text.len, &report) == GC_OK);
    assert(report.version.len == 4 && !memcmp(report.version.s, "3.04", 4) && report.epochs == count);
    const char *xyz = strstr(text.s, "APPROX POSITION XYZ");
    double x, y, z;
    assert(xyz && xyz - text.s >= 60 && sscanf(xyz - 60, "%lf%lf%lf", &x, &y, &z) == 3 && !x && !y && !z);

    st_output output = {.dir = "obs", .kind = ST_OUT_RINEX, .rinex_version = "3.04", .period = ST_RINEX_DAILY};
    st_pipeline p = {.id = "base", .outputs = &output, .n_outputs = 1};
    st_config cfg = {.pipelines = &p, .n_pipelines = 1};
    sj *list = st_records_list(&cfg, ".");
    const sj *file = first_file(list);
    uint64_t written, expected;
    bool complete;
    assert(file && sj_as_u64(sj_get(file, "epochs"), &written) && written == report.epochs);
    assert(sj_as_u64(sj_get(file, "expected_epochs"), &expected) && expected == 2880);
    assert(sj_as_bool(sj_get(file, "complete"), &complete) && complete == ready);
    sj_free(list);
    ge_obs_report_free(&report);

    /* Même nom, attribut encore présent mais contenu tronqué. */
    assert(!truncate(files[0].s, (off_t)(size - 1)));
    list = st_records_list(&cfg, ".");
    file = first_file(list);
    assert(file && !sj_get(file, "complete") && !sj_get(file, "epochs"));
    sj_free(list);
    ge_ds_free(&text);
    ge_ds_free(&err);
    ge_ds_free(&day);
    ge_ds_free(&files[0]);
    ge_ds_free(&files[1]);
}

int main(void)
{
    assert(!mkdir("tampon", 0700));
    const int64_t day = 1704067200; /* 1er janvier 2024, UTC */
    check(day, 2880, true);
    check(day, 2736, true); /* exactement 95 % */
    check(day, 2735, false);
    check((int64_t)time(nullptr) / 86400 * 86400, 2880, false);
    puts("RINEX 3.04 relu, couverture à 95 %, jour en cours et troncature vérifiés.");
    return 0;
}
