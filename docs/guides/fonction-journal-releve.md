# Lire le journal des relèves dans Vigie

Dans **État › Journal**, choisissez un **Récepteur**. Les chaînes configurées avec au moins
deux entrées récepteur ont un historique de relève. Le nom affiché dans le filtre est celui
du récepteur dans Vigie. Chaque ligne précise la chaîne, l'entrée sélectionnée et le motif
du changement. Les entrées qui apportent seulement des éphémérides sont exclues.

## Le principal est-il revenu ?

Une ligne **Principal → Secours 1** avec **Sans secours pendant 7 s** signifie qu'une seule
entrée a fourni des observations utiles pendant ces sept secondes. Si le principal revient,
la ligne **Retour d'une entrée** indique que la chaîne dispose de nouveau d'un secours.
La Station peut attendre avant de revenir au principal. La ligne **Retour à l'entrée
prioritaire** confirme ce dernier changement.

Une nouvelle période commence dès que l'entrée sélectionnée ou la disponibilité des entrées
change. L'âge indiqué pour chaque observation est celui qu'elle avait au début de la période.
Une entrée sans nouvelle mesure pendant le délai de relève de la chaîne
(`failover_after_s`, au moins une seconde), ou déclarée figée par le sélecteur, ne compte
plus comme disponible. Une entrée peut encore être sélectionnée alors qu'aucune mesure
utile n'arrive. Consultez aussi les sorties.

## Les corrections ont-elles continué ?

Pour chaque sortie de diffusion activée, le journal mesure le plus long intervalle sans
écriture locale d'observation RTCM dans la période, début et fin compris.

| Indication | Lecture |
| --- | --- |
| Observations écrites | Des observations ont été écrites et aucun intervalle n'a atteint le délai de relève. |
| Interruption constatée | Des observations ont été écrites, mais un intervalle a atteint ce délai. |
| Aucune observation écrite | La sortie est restée muette pendant toute la période, au moins aussi longue que ce délai. |
| Pas encore d'écriture observée | La période est trop courte pour conclure. |

Une référence de position, une trame mise en attente ou un enregistrement sur disque ne
comptent pas comme une écriture d'observation. Une sortie locale sans client peut rester
muette. Les écritures ne prouvent pas que le rover a reçu les corrections.

## Ordre et conservation

Vigie montre d'abord les périodes les plus récentes. L'ordre et la durée reposent sur
le temps écoulé depuis le démarrage. La date affichée reste celle que la Station indiquait
au moment du changement, même si sa montre a ensuite reculé. Les 32 dernières périodes
de chaque chaîne restent en mémoire jusqu'au redémarrage. Le filtre de période inclut
toute relève encore en cours, même si elle a commencé avant la fenêtre choisie.
**Télécharger le journal** conserve les lignes visibles avec les filtres choisis.

La lecture du journal ne commande aucune commutation. Le
[contrôle croisé](fonction-controle-croise.md) compare séparément les récepteurs d'une même
antenne. Il ne faut pas déclarer un groupe d'antenne pour suivre une relève.
