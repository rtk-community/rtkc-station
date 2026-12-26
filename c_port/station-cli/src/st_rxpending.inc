/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Intention locale de conserver le profil. Ne contient ni code de maintenance
 * ni identifiant de connexion. Une marque ne déclenche jamais une commande. */
#include "station/st_files.h"
#include "station/st_update.h"

static bool pending_path(ge_ds *path, const char *dir, const char *dev)
{
    /* Un même lien by-id peut changer de numéro tty au redémarrage.
     * Le chemin complet et le débit restent contrôlés à la relecture. */
    if (!dev || !*dev) return false;
    char key[65];
    st_upd_sha256_hex(dev, strlen(dev), key);
    st_ds_printf(path, "%s/reglage-%s.json", dir, key);
    return !path->oom;
}

static const char *pending_str(const sj *o, const char *key)
{
    const char *p;
    size_t n;
    return sj_as_str(sj_get(o, key), &p, &n) && n && n == strlen(p) ? p : nullptr;
}

static sj *pending_read(const char *dir, const char *device, uint32_t baud)
{
    ge_ds path = {0}, text = {0};
    sj *o = nullptr;
    if (pending_path(&path, dir, device) && !st_cf_read_secret(path.s, 4096, &text)) {
        o = sj_parse(text.s, text.len);
        if (o) {
            uint64_t saved;
            const char *d = pending_str(o, "device"), *m = pending_str(o, "model");
            if (!d || strcmp(d, device) || !sj_as_u64(sj_get(o, "baud"), &saved) || saved != baud ||
                !pending_str(o, "port") || !m ||
                (strcmp(m, "ublox_f9p") && strcmp(m, "ublox_x20p") && strcmp(m, "unicore_um980") &&
                 strcmp(m, "unicore_um982") && strcmp(m, "septentrio_mosaic"))) {
                sj_free(o);
                o = nullptr;
            }
        }
    }
    ge_ds_free(&path);
    ge_ds_free(&text);
    return o;
}

sj *st_rx_pending_list(const char *dir, const st_config *cfg)
{
    sj *list = sj_arr();
    if (!list) return nullptr;
    for (size_t i = 0; i < cfg->n_pipelines; i++) {
        const st_pipeline *p = &cfg->pipelines[i];
        for (size_t k = 0; k < p->n_inputs; k++) {
            const st_input *in = &p->inputs[k];
            if (in->kind != ST_IN_SERIAL) continue;
            sj *o = pending_read(dir, in->device, in->baud);
            if (!o) continue;
            if (!pending_str(o, "identity")) {
                sj_free(o);
                continue;
            }
            sj *item = sj_obj();
            bool ok = item && sj_set(item, "pipeline", sj_str(p->id)) && sj_set(item, "index", sj_u64(k)) &&
                      sj_set(item, "model", sj_str(pending_str(o, "model"))) && sj_set(item, "baud", sj_u64(in->baud));
            sj_free(o);
            if (!ok) sj_free(item);
            if (!ok || !sj_push(list, item)) {
                sj_free(list);
                return nullptr;
            }
        }
    }
    return list;
}

static bool pending_write(const char *dir, const st_rxreq *r, const char *model, const char *backup,
                          const rx_identity *identity)
{
    ge_ds path = {0}, t = {0};
    sj *o = sj_obj();
    bool ok = o && pending_path(&path, dir, r->input.device) &&
              sj_set(o, "device", sj_str(r->input.device)) && sj_set(o, "baud", sj_u64(r->input.baud)) &&
              sj_set(o, "port", sj_str(r->port)) && sj_set(o, "model", sj_str(model)) &&
              sj_set(o, "identity", sj_str(identity->key)) &&
              sj_set(o, "backup", backup ? sj_str(backup) : sj_null());
    if (ok) {
        sj_write(&t, o);
        ok = !t.oom && !st_cf_publish(path.s, t.s, t.len, true);
    }
    sj_free(o);
    ge_ds_free(&path);
    ge_ds_free(&t);
    return ok;
}

static void pending_clear(const char *dir, const st_setup_input *in)
{
    ge_ds path = {0};
    if (pending_path(&path, dir, in->device)) (void)st_cf_remove_secret(path.s);
    ge_ds_free(&path);
}

static void pending_restored(const char *dir, const st_rxreq *r)
{
    sj *o = pending_read(dir, r->input.device, r->input.baud);
    if (!o) return;
    const char *name = pending_str(o, "backup");
    if (name && !strcmp(name, r->backup)) pending_clear(dir, &r->input);
    sj_free(o);
}
