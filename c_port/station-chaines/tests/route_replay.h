/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef ROUTE_REPLAY_H
#define ROUTE_REPLAY_H
/* Seulement lié à test_station_chaines. Le service ne connaît pas ces modes. */
enum route_pass { ROUTE_CURRENT, ROUTE_PREVIOUS, ROUTE_MODEL };
extern enum route_pass route_pass;
#endif
