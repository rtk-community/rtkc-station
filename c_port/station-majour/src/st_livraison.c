/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "station/st_update.h"
#include "station/st_enligne.h"
#include <string.h>

/* La clé épinglée du hub authentifie le plan. Seule la clé de publication embarquée
 * authentifie la version. Les deux signatures doivent désigner le même exécutable. */
bool st_upd_check_delivery(const sj *body, const char *key, const char *edition, const char *arch,
                           const char *current, ge_ds *err)
{
    if (!st_upd_check_announce(body, key, edition, arch, current, err))
        return false;
    const sj *hub = sj_get(sj_get(body, "release"), "manifest");
    const sj *project = sj_get(hub, "project");
    const sj *official = sj_get(project, "manifest");
    const char *version, *sig;
    size_t vn, sn;
    static const char *const fields[] = {"version", "edition", "arch", "size", "sha256"};
    bool ok = official && sj_as_str(sj_get(hub, "version"), &version, &vn) && strlen(version) == vn &&
              sj_as_str(sj_get(project, "signature"), &sig, &sn) && sn == strlen(sig) &&
              st_online_valid(project, st_online_key(), arch, version);
    for (size_t i = 0; ok && i < sizeof fields / sizeof *fields; i++)
        ok = sj_eq(sj_get(hub, fields[i]), sj_get(official, fields[i]));
    if (!ok)
        ge_ds_cat(err, "signature officielle du projet absente, invalide ou destinée à un autre programme");
    return ok;
}
