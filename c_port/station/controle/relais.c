/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../../station-appairage/src/st_webrelay.c"
#include <assert.h>

static int check(short reason, bool body)
{
    struct event_base *base = event_base_new();
    struct bufferevent *browser[2], *up[2];
    assert(base && !bufferevent_pair_new(base, 0, browser) && !bufferevent_pair_new(base, 0, up));
    pipe_t *p = calloc(1, sizeof(*p));
    assert(p);
    R.pipes = p;
    p->a = browser[0];
    p->b = up[0];
    assert(!bufferevent_disable(browser[1], EV_READ));
    assert(!bufferevent_enable(p->a, EV_WRITE));
    const char data[] = "réponse";
    if (body) assert(!bufferevent_write(p->a, data, sizeof(data)));
    relay_event(p->b, reason, p);
    bool drain = body && reason == BEV_EVENT_EOF;
    bool ok = (R.pipes != nullptr) == drain;
    if (R.pipes && drain) {
        assert(!bufferevent_enable(browser[1], EV_READ));
        event_base_loop(base, EVLOOP_NONBLOCK);
        char got[sizeof(data)];
        ok = !R.pipes && bufferevent_read(browser[1], got, sizeof(got)) == sizeof(got) && !memcmp(data, got, sizeof(got));
    }
    st_webrelay_close();
    bufferevent_free(browser[1]);
    bufferevent_free(up[1]);
    event_base_loop(base, EVLOOP_NONBLOCK);
    event_base_free(base);
    printf("Réponse %d %d %s\n", (int)reason, (int)body, ok ? "OK" : "ECHEC");
    return ok ? 0 : 1;
}

int main(void)
{
    return check(BEV_EVENT_EOF, true) + check(BEV_EVENT_EOF, false) + check(BEV_EVENT_ERROR, true);
}
