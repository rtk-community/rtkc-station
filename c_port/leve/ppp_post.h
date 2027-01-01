/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 RTK Community */
/* `gnss-ppp post` et ses outils (port de crates/hub/src/bin/gnss_ppp.rs) : voir ppp_post.c. */
#ifndef MH_PPP_POST_H
#define MH_PPP_POST_H

#include <stddef.h>

#include "buf.h"
#include "compat.h"

#include "gnss_engine/ge_ppp.h"
#include "gnss_engine/ge_products.h"
#include "gnss_engine/ge_stream.h"

/* `post` : argv sans le nom de la commande ; 0, ou -1 et le message (sortie « Error: … »). */
NODISCARD int mh_ppp_post(int argc, char **argv, char *err, size_t el);
/* parse_systems : 0, ou -1 et « constellation inconnue : … ». */
NODISCARD int mh_ppp_parse_systems(const char *s, gc_constellation *out, size_t cap, size_t *n, char *err, size_t el);
/* read_rtcm : `on(ctx, époque, lecteur)` rend 1 s'il garde l'époque, 0 sinon, -1 pour arrêter
 * (mémoire). Lecteur final dans *out (ge_feeder_free). */
NODISCARD int mh_ppp_read_rtcm(const char *path, bool has_near, ge_epoch near,
			       int (*on)(void *ctx, ge_epoch_obs *e, const ge_feeder *fd), void *ctx, ge_feeder *out,
			       char *err, size_t el);
/* receiver_calibration : modèle (emprunté à atx) ou nullptr ; repli sans radôme annoncé sur la
 * sortie d'erreur. */
const ge_antenna_model *mh_ppp_receiver_calibration(const ge_antex *atx, const char *type, size_t tn,
						    const char *serial, size_t sn, const char *qui,
						    ge_antenna_match *how);
/* no_radome_note(qui, type, used). */
void mh_ppp_no_radome_note(const char *qui, const char *antenna_type, size_t tn, const char *used, size_t un,
			   mh_buf *out);
/* utc_string : « AAAA-MM-JJTHH:MM:SS.sssZ ». */
void mh_ppp_utc_string(ge_epoch t, char out[40]);

#endif
