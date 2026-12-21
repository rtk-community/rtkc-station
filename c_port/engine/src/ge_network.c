/* Ajustement réseau par lignes de base : port de crates/gnss-engine/src/network.rs. */
#include "gnss_engine/ge_network.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "c_port/linalg.h"

void ge_network_config_default(ge_network_config *c)
{
    if (!c) return;
    c->sigma_prior = 0.01;
    c->min_link_sigma = 0.003;
    c->k = 2.5;
    c->max_iter = 20;
}

void ge_network_result_free(ge_network_result *r)
{
    if (!r) return;
    free(r->stations);
    free(r->link_residuals);
    memset(r, 0, sizeof *r);
}

static double norm3(const double a[3])
{
    return sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

typedef struct {
    size_t n, nl;
    const ge_link *links; /* retenues */
    const double *w_link, *w_prior;
} net_t;

static void apply(const net_t *s, const double *x, double *y)
{
    for (size_t i = 0; i < s->n; i++) y[i] = s->w_prior[i] * x[i];
    for (size_t k = 0; k < s->nl; k++) {
        const ge_link *l = &s->links[k];
        double w = s->w_link[k], d = x[l->to] - x[l->from];
        y[l->to] += w * d;
        y[l->from] -= w * d;
    }
}

/* Somme de f64 à la Rust (neutre −0). */
static double dsum_prod(const double *a, const double *b, size_t n)
{
    double s = -0.0;
    for (size_t i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

/* Gradient conjugué préconditionné ; x (entrée x0, sortie solution). work : 5 n doubles. */
static void cg(const net_t *s, const double *b, double *x, double *work)
{
    size_t n = s->n;
    double *diag = work, *r = work + n, *z = work + 2 * n, *p = work + 3 * n, *ap = work + 4 * n;
    memcpy(diag, s->w_prior, n * sizeof *diag);
    for (size_t k = 0; k < s->nl; k++) {
        diag[s->links[k].to] += s->w_link[k];
        diag[s->links[k].from] += s->w_link[k];
    }
    apply(s, x, ap);
    for (size_t i = 0; i < n; i++) r[i] = b[i] - ap[i];
    for (size_t i = 0; i < n; i++) z[i] = r[i] / diag[i];
    memcpy(p, z, n * sizeof *p);
    double rz = dsum_prod(r, z, n);
    double bn = fmax(sqrt(dsum_prod(b, b, n)), 1e-30);
    for (size_t it = 0; it < 4 * n + 50; it++) {
        if (sqrt(dsum_prod(r, r, n)) < 1e-12 * bn) break;
        apply(s, p, ap);
        double pap = dsum_prod(p, ap, n);
        if (pap <= 0.0) break;
        double alpha = rz / pap;
        for (size_t i = 0; i < n; i++) {
            x[i] += alpha * p[i];
            r[i] -= alpha * ap[i];
        }
        for (size_t i = 0; i < n; i++) z[i] = r[i] / diag[i];
        double rz_new = dsum_prod(r, z, n);
        double beta = rz_new / rz;
        rz = rz_new;
        for (size_t i = 0; i < n; i++) p[i] = z[i] + beta * p[i];
    }
}

static size_t find(size_t *p, size_t i)
{
    size_t r = i;
    while (p[r] != r) r = p[r];
    size_t j = i;
    while (p[j] != r) {
        size_t next = p[j];
        p[j] = r;
        j = next;
    }
    return r;
}

int ge_network_adjust(size_t n, const ge_link *links_in, size_t nl_in, const ge_network_config *cfg,
                      ge_network_result *out)
{
    if (!cfg || !out || (!links_in && nl_in)) return GC_ERR_NULL;
    memset(out, 0, sizeof *out);
    int rc = GC_ERR_NOMEM;
    size_t nn = n ? n : 1, nll = nl_in ? nl_in : 1, w5;
    if (ckd_mul(&w5, nn, (size_t)5)) return GC_ERR_NOMEM;
    ge_link *links = malloc(nll * sizeof *links);
    double *w_link = malloc(nll * sizeof *w_link), *w_prior = malloc(nn * sizeof *w_prior);
    size_t *n_links = calloc(nn, sizeof *n_links), *parent = malloc(nn * sizeof *parent),
           *comp = malloc(nn * sizeof *comp), *comp_size = calloc(nn, sizeof *comp_size);
    double(*u)[3] = calloc(nn, sizeof *u), (*new_u)[3] = calloc(nn, sizeof *new_u);
    double *b = malloc(nn * sizeof *b), *x = malloc(nn * sizeof *x), *work = malloc(w5 * sizeof *work);
    ge_station_result *st = calloc(nn, sizeof *st);
    double *res = malloc(nll * sizeof *res);
    if (!links || !w_link || !w_prior || !n_links || !parent || !comp || !comp_size || !u || !new_u || !b || !x ||
        !work || !st || !res)
        goto fin;

    size_t nl = 0;
    for (size_t k = 0; k < nl_in; k++) {
        const ge_link *l = &links_in[k];
        if (l->from < n && l->to < n && l->from != l->to && isfinite(l->l[0]) && isfinite(l->l[1]) &&
            isfinite(l->l[2]))
            links[nl++] = *l;
    }
    for (size_t k = 0; k < nl; k++) w_link[k] = 1.0 / cp_powi(fmax(links[k].sigma, cfg->min_link_sigma), 2);
    double w0 = 1.0 / cp_powi(cfg->sigma_prior, 2);
    for (size_t i = 0; i < n; i++) w_prior[i] = w0;
    for (size_t k = 0; k < nl; k++) {
        n_links[links[k].from]++;
        n_links[links[k].to]++;
    }
    for (size_t i = 0; i < n; i++) parent[i] = i;
    for (size_t k = 0; k < nl; k++) {
        size_t a = find(parent, links[k].from), c = find(parent, links[k].to);
        if (a != c) parent[a] = c;
    }
    for (size_t i = 0; i < n; i++) comp[i] = find(parent, i);
    for (size_t i = 0; i < n; i++)
        for (size_t j = 0; j < n; j++) comp_size[i] += comp[j] == comp[i];

    net_t s = {n, nl, links, w_link, w_prior};
    size_t iterations = 0;
    for (size_t it = 0; it < cfg->max_iter; it++) {
        iterations = it + 1;
        for (int k = 0; k < 3; k++) {
            for (size_t i = 0; i < n; i++) b[i] = 0.0;
            for (size_t q = 0; q < nl; q++) {
                b[links[q].to] += w_link[q] * links[q].l[k];
                b[links[q].from] -= w_link[q] * links[q].l[k];
            }
            for (size_t i = 0; i < n; i++) x[i] = u[i][k];
            cg(&s, b, x, work);
            for (size_t i = 0; i < n; i++) new_u[i][k] = x[i];
        }
        double change = 0.0;
        for (size_t i = 0; i < n; i++) {
            double d[3] = {new_u[i][0] - u[i][0], new_u[i][1] - u[i][1], new_u[i][2] - u[i][2]};
            change = fmax(change, norm3(d));
        }
        memcpy(u, new_u, n * sizeof *u);
        bool changed = false;
        for (size_t i = 0; i < n; i++) {
            if (n_links[i] == 0 || comp_size[i] < 3) continue;
            double r = norm3(u[i]) / cfg->sigma_prior;
            double w = w0 * (r > cfg->k ? fmax(exp(1.0 - cp_powi(r / cfg->k, 2)), 1e-4) : 1.0);
            if (fabs(w - w_prior[i]) > 1e-6 * w0) changed = true;
            w_prior[i] = w;
        }
        if (!changed && change < 1e-5) break;
    }
    for (size_t q = 0; q < nl; q++) {
        const double *ut = u[links[q].to], *uf = u[links[q].from];
        double d[3] = {(ut[0] - uf[0]) - links[q].l[0], (ut[1] - uf[1]) - links[q].l[1],
                       (ut[2] - uf[2]) - links[q].l[2]};
        res[q] = norm3(d) * sqrt(w_link[q]);
    }
    for (size_t i = 0; i < n; i++) {
        memcpy(st[i].u, u[i], sizeof st[i].u);
        st[i].prior_weight = w_prior[i] / w0;
        st[i].n_links = n_links[i];
        st[i].component_size = comp_size[i];
        st[i].identifiable = comp_size[i] >= 3;
    }
    out->stations = st;
    out->n_stations = n;
    out->link_residuals = res;
    out->n_link_residuals = nl;
    out->iterations = iterations;
    st = nullptr;
    res = nullptr;
    rc = GC_OK;
fin:
    free(links);
    free(w_link);
    free(w_prior);
    free(n_links);
    free(parent);
    free(comp);
    free(comp_size);
    free(u);
    free(new_u);
    free(b);
    free(x);
    free(work);
    free(st);
    free(res);
    return rc;
}
