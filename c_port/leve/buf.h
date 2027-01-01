/*
 * mh_buf : tampon d'octets qui grandit, avec un plafond fixé à la création.
 *
 * Propriété : le tampon possède `data` ; mh_buf_free le libère. Toute écriture qui dépasserait
 * `max` (ou manquerait de mémoire) échoue, laisse le contenu inchangé et pose l'erreur COLLANTE
 * `failed` : on écrit une suite d'éléments, puis on vérifie une seule fois mh_buf_failed()
 * (NODISCARD) avant de se servir du résultat. Aucune croissance sans borne.
 * `data` est toujours terminé par un zéro (non compté dans `len`) dès qu'il est alloué.
 */
#ifndef MH_BUF_H
#define MH_BUF_H

#include <stdarg.h>
#include <stddef.h>

#include "compat.h"

typedef struct {
	char *data;
	size_t len;
	size_t cap;
	size_t max; /* plafond de len ; 0 = valeur par défaut (16 Mio) */
	bool failed; /* une écriture a échoué (erreur collante) */
} mh_buf;

#define MH_BUF_DEFAULT_MAX ((size_t)16 * 1024 * 1024)
/* Corps d'une réponse HTTP : le hub sert des fichiers qu'il a lui-même acceptés (version de la
 * Station : 256 Mio au plus ; firmware d'un récepteur : 128 Mio). Le Rust ne plafonne pas ses
 * réponses ; ici le plafond est le double du plus gros fichier accepté. */
#define MH_RESP_BODY_MAX ((size_t)512 * 1024 * 1024)

/* Une heure d'archive RTCM d'une base : 16 Mio ne suffisent pas à une base à haute cadence
 * (10 Hz, toutes constellations). Au-delà de ce plafond le fichier est refusé. */
#define MH_ARCHIVE_HOUR_MAX ((size_t)256 * 1024 * 1024)

void mh_buf_init(mh_buf *b, size_t max);
/* Place pour `extra` octets de plus : 0, ou -1 (et `failed`) si impossible. */
NODISCARD int mh_buf_reserve(mh_buf *b, size_t extra);
void mh_buf_put(mh_buf *b, const void *d, size_t n);
void mh_buf_puts(mh_buf *b, const char *s);
void mh_buf_putc(mh_buf *b, char c);
void mh_buf_putf(mh_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void mh_buf_vputf(mh_buf *b, const char *fmt, va_list ap) __attribute__((format(printf, 2, 0)));
/* Vrai si une écriture a échoué depuis l'initialisation (ou le dernier mh_buf_reset). */
NODISCARD bool mh_buf_failed(const mh_buf *b);
void mh_buf_reset(mh_buf *b);
/* Rend `data` à l'appelant (qui le libère avec free) et remet le tampon à vide. */
NODISCARD char *mh_buf_steal(mh_buf *b, size_t *len);
void mh_buf_free(mh_buf *b);

#endif
