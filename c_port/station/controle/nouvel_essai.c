/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../../station-chaines/src/st_chaines.c"
#include <assert.h>

int main(void)
{
    FILE *rng = fopen("/proc/sys/net/ipv4/ip_local_port_range", "r");
    int lo = 0, hi = 0;
    assert(rng && fscanf(rng, "%d%d", &lo, &hi) == 2);
    fclose(rng);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int port = 22861;
    for (; port < 22961; ++port) {
        if (port >= lo && port <= hi) continue;
        addr.sin_port = htons((uint16_t)port);
        if (!bind(fd, (const struct sockaddr *)&addr, sizeof(addr))) break;
    }
    assert(port < 22961 && !listen(fd, 1));
    char text[48];
    snprintf(text, sizeof(text), "127.0.0.1:%d", port);
    st_chaines c = {.base = event_base_new()};
    pipe_rt pr = {.c = &c};
    st_output dst = {.kind = ST_OUT_TCP_SERVER, .listen = text};
    st_output_status status = {0};
    out_rt o = {.pr = &pr, .o = &dst, .st = &status};
    o.timer = evtimer_new(c.base, lis_resume, &o);
    server_start(&o);
    bool retry = !o.lis && status.last_error && event_pending(o.timer, EV_TIMEOUT, nullptr);
    close(fd);
    if (retry) {
        event_active(o.timer, EV_TIMEOUT, 1);
        event_base_loop(c.base, EVLOOP_NONBLOCK);
    }
    bool ok = retry && o.lis && !status.last_error && !strcmp(status.state, "listening");
    printf("Réouverture %s\n", ok ? "OK" : "ECHEC");
    event_free(o.timer);
    if (o.lis) evconnlistener_free(o.lis);
    free(o.err);
    event_base_free(c.base);
    return ok ? 0 : 1;
}
