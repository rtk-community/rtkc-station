/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/* Résolution d'un nom (getaddrinfo) dans un fil à part : la boucle de la Station n'attend jamais
 * le serveur de noms. Un nom déjà en cours de résolution n'est pas demandé deux fois : il y a au
 * plus un fil par nom, et ST_RESOLVE_MAX fils en tout, même si le serveur ne répond plus.
 * L'attente a un délai et peut être abandonnée ; le fil, que rien ne peut interrompre dans
 * getaddrinfo, finit alors seul et libère ce qu'il tient.
 * Écart voulu avec la Station Rust de référence, qui essaie les adresses d'un nom sous un seul
 * délai : ici le délai est partagé entre elles (st_addrs_delai), pour qu'une première adresse
 * muette n'empêche pas d'essayer les suivantes. Une adresse seule garde le délai de la référence.
 * Autre écart voulu : l'erreur d'un caster dit toujours que c'est le serveur de noms qui ne répond pas. */
#ifndef ST_RESOLVE_H
#define ST_RESOLVE_H

#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <event2/event.h>

#define ST_RESOLVE_MAX 32

/* Adresses d'un nom, port compris, dans l'ordre du système (16 au plus). */
typedef struct {
    struct sockaddr_storage a[16];
    socklen_t l[16];
    size_t n;
} st_addrs;

/* a : adresses trouvées ; a nullptr : échec, err donne le texte de l'erreur, ou nullptr si le délai
 * est dépassé. */
typedef void (*st_resolve_cb)(void *arg, const st_addrs *a, const char *err);
typedef struct st_resolve st_resolve;

/* Résout `host` (nom ou adresse) : cb est appelé une fois, plus tard, depuis la boucle, au bout de
 * delai_s secondes au plus ; la poignée est alors déjà libérée. nullptr si mémoire épuisée. */
[[nodiscard]] st_resolve *st_resolve_start(struct event_base *base, const char *host, uint16_t port, unsigned delai_s,
                                           st_resolve_cb cb, void *arg);
/* Abandon : aucun rappel ensuite. */
void st_resolve_cancel(st_resolve *r);

/* La même chose hors de la boucle (fil ou commande) : attend delai_ms (négatif : sans délai) ou
 * jusqu'à ce que cancel_fd (négatif : aucun) soit lisible. 0 : trouvé ; -1 : échec, texte dans *err
 * (à libérer ; nullptr si mémoire épuisée) ; -2 : délai dépassé ou arrêt demandé. */
[[nodiscard]] int st_resolve_wait(const char *host, uint16_t port, int64_t delai_ms, int cancel_fd, st_addrs *a,
                                  char **err);

/* Part de l'adresse i dans un délai de connexion partagé entre les n adresses d'un nom : 2 s au
 * moins. reste_ms (négatif : aucun) est ce qui reste du délai total de l'appelant : une adresse suivie
 * d'autres n'en prend que sa part, même sous 2 s ; la dernière n'est bornée que par ce total. */
int64_t st_addrs_part_ms(size_t n, size_t i, int64_t connexion_ms, int64_t reste_ms);
/* La même, pour un minuteur de la boucle. */
struct timeval st_addrs_delai(const st_addrs *a, size_t i, unsigned connexion_s, int64_t reste_ms);

#endif
