/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ST_IMU_H
#define ST_IMU_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int fd;
    bool antenna, dropping, tilted, alarm;
    char line[48];
    size_t n;
    uint64_t samples, rejected, shocks, last_ms, shock_ms, since, evaluated, stable_ms;
    unsigned baseline;
    double ref[3], angle;
} st_imu;

st_imu *st_imu_open(const char *fifo, bool antenna);
void st_imu_poll(st_imu *s, uint64_t now);
void st_imu_feed(st_imu *s, const void *buf, size_t n, uint64_t now);
bool st_imu_fresh(const st_imu *s, uint64_t now);
void st_imu_free(st_imu *s);
#endif
