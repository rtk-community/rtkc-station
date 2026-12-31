/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Pilote les rappels Libevent dans l'ordre choisi, sans socket ni attente. */
#include "../src/st_chaines.c"

/* Les assertions pilotent aussi les tampons de cet essai. */
#undef NDEBUG
#include <assert.h>

static int failures;

static client *request(out_rt *o, unsigned port)
{
    static const char req[] = "GET /BASE HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\n\r\n";
    struct sockaddr_in peer = {.sin_family = AF_INET, .sin_port = htons(port),
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    client *head = o->clients;
    on_accept(nullptr, -1, (struct sockaddr *)&peer, sizeof peer, o);
    client *k = o->clients;
    assert(k && k != head);
    struct evbuffer *in = bufferevent_get_input(k->bev);
    assert(evbuffer_unfreeze(in, 0) == 0);
    assert(evbuffer_add(in, req, sizeof req - 1) == 0);
    assert(evbuffer_freeze(in, 0) == 0);
    lc_head(k->bev, k);
    assert(k->phase == 1 && k->writing);
    static const char ok[] = "HTTP/1.1 200 OK\r\n";
    const uint8_t *header = evbuffer_pullup(bufferevent_get_output(k->bev), sizeof ok - 1);
    assert(header && memcmp(header, ok, sizeof ok - 1) == 0);
    return k;
}

static void finish_200(client *k)
{
    struct evbuffer *out = bufferevent_get_output(k->bev);
    assert(evbuffer_unfreeze(out, 1) == 0);
    assert(evbuffer_drain(out, evbuffer_get_length(out)) == 0);
    assert(evbuffer_freeze(out, 1) == 0);
    cl_write_done(k->bev, k);
    assert(k->phase == 2 && k->sub);
}

static void counts(const char *step, const out_rt *o, size_t places, size_t clients, uint64_t sessions)
{
    assert(o->n_clients == places && o->pending == 0);
    assert(o->st->sessions == sessions && o->st->bytes_sent == 0 && o->st->frames_sent == 0);
    if (o->st->clients != clients) {
        fprintf(stderr, "%s : %zu clients établis, attendu %zu\n", step, o->st->clients, clients);
        failures++;
    }
}

int main(void)
{
    st_chaines c = {.base = event_base_new()};
    st_pipeline p = {0};
    st_pipeline_status ps = {0};
    pipe_rt pr = {.c = &c, .btx.cap = 4, .router = st_router_new(nullptr, &p, &ps, nullptr, nullptr, nullptr)};
    assert(c.base && pr.router);
    st_output cfg = {.kind = ST_OUT_NTRIP_CASTER, .listen = "test", .mountpoint = "BASE", .max_clients = 2};
    st_output_status status = {0};
    out_rt o = {.pr = &pr, .o = &cfg, .st = &status};

    client *a = request(&o, 1), *b = request(&o, 2);
    counts("deux 200 en attente", &o, 2, 0, 0);
    finish_200(b);
    counts("200 de B envoyé avant celui de A", &o, 2, 1, 1);
    finish_200(a);
    counts("200 de A envoyé en dernier", &o, 2, 2, 2);
    cl_event(b->bev, BEV_EVENT_EOF, b);
    counts("B parti", &o, 1, 1, 2);
    cl_event(a->bev, BEV_EVENT_EOF, a);
    counts("A parti", &o, 0, 0, 2);

    a = request(&o, 1);
    b = request(&o, 2);
    finish_200(a);
    cl_event(a->bev, BEV_EVENT_EOF, a);
    counts("A parti avant l'envoi du 200 de B", &o, 1, 0, 3);
    finish_200(b);
    counts("200 de B envoyé après le départ de A", &o, 1, 1, 4);
    cl_event(b->bev, BEV_EVENT_EOF, b);

    a = request(&o, 1);
    b = request(&o, 2);
    cl_timeout(-1, 0, a);
    counts("A a expiré avant l'envoi de son 200", &o, 1, 0, 4);
    finish_200(b);
    counts("200 de B envoyé après expiration de A", &o, 1, 1, 5);
    cl_event(b->bev, BEV_EVENT_EOF, b);
    counts("les deux places sont à nouveau libres", &o, 0, 0, 5);

    assert(!o.clients && !pr.btx.head);
    st_router_free(pr.router);
    event_base_free(c.base);
    if (failures) return EXIT_FAILURE;
    puts("Caster local : compte des clients vérifié pour les trois scénarios");
    return EXIT_SUCCESS;
}
