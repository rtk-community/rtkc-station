<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Lire le diagnostic assisté

Ouvrir **Fonctions › Diagnostic assisté**. Si un problème est repéré à l’accueil, son bandeau mène directement au bilan. Le lien **Voir les mesures** ouvre la page qui permet de vérifier une piste. Les contrôles et les conseils ne commandent aucun appareil.

## Par où commencer

| Niveau | Exemple | Vérification suggérée |
| --- | --- | --- |
| Critique | Court-circuit, circuit ouvert ou disparition d’un courant auparavant détecté | Vérifier le montage de l’antenne et du répartiteur. Faire contrôler le câble et les connecteurs selon les consignes du fabricant. |
| Majeur | Perte de réception, surcharge du récepteur, refus du caster, sortie série indisponible, erreur d’enregistrement ou forte baisse durable de signal | Identifier l’entrée ou la sortie touchée. Comparer les récepteurs puis suivre le conseil de la carte. |
| Mineur | Corrections en attente (caster, sortie locale ou port série trop lent), reconnexion ou baisse durable modérée | Comparer le débit sortant, les autres liaisons et le ciel. Vérifier si le phénomène se répète. |
| Inconnu | Rapport matériel absent ou ancien, lecture interrompue | Attendre une nouvelle lecture. Vérifier les mesures que le récepteur fournit. |
| Information | Apprentissage en cours ou état électrique normal | Vérifier le contexte avant d’interpréter l’indication. |

Un récepteur peut indiquer un défaut électrique à son entrée d’antenne sans pouvoir situer la panne. Une antenne passive ou un répartiteur peut expliquer l’absence de courant. Un état électrique normal ne garantit pas une bonne transmission radio. La Station ne mesure pas l’atténuation du coaxial, la tension ni l’intensité du courant.

## Comment la Station apprend le signal habituel

Pour chaque entrée active, le logiciel C compare le signal L1 des satellites à ce qu’il a observé sur cette entrée. Il conserve les valeurs en mémoire lorsque les historiques de Vigie sont activés. Rien n’est envoyé à un service d’analyse. Aucun fichier supplémentaire n’est créé.

1. À chaque relevé de dix secondes, il retient le meilleur signal L1 par satellite et la médiane supérieure d’au moins quatre satellites. Les élévations connues inférieures à 15° sont écartées. Il faut une entrée en réception avec une trame récente.
2. Chaque période de cinq minutes doit compter au moins 25 relevés valides. La moyenne de la période est comparée à la médiane de 12 à 72 périodes de référence précédentes. Compter au moins une heure pour constituer la référence.
3. Le seuil de baisse proposé est le plus élevé entre 4 dB et trois fois l’écart absolu médian multiplié par 1,4826. Les baisses qui atteignent ce seuil ne sont pas intégrées dans la référence.
4. Trois périodes consécutives au seuil déclenchent un avis mineur. Trois périodes consécutives au double du seuil déclenchent un avis majeur. Une période incomplète interrompt la série. Une période revenue sous le seuil lève cet avis.

Le changement d’entrée, le redémarrage, la désactivation des historiques et les sauts d’horloge réinitialisent cette référence. Une absence prolongée de relevés peut également relancer l’apprentissage. Un problème déjà présent pendant l’apprentissage peut passer inaperçu. Ces seuils sont des repères logiciels à valider sur le terrain.

## Périmètre et précautions

Les indications électriques doivent dater de moins de deux minutes. Elles décrivent l’entrée active ou l’unique entrée du récepteur si la diffusion est interrompue. La Station écarte les bases voisines du diagnostic électrique local. Si un complément de constellations a ajouté des mesures, le bilan avertit que le ciel peut combiner plusieurs sources. Le bilan distingue les entrées physiques et les flux dérivés. Les alertes réseau s’appuient sur les états de sortie et sur le dernier rapport réseau disponible dans Diagnostics. Un ancien bilan ne déclenche pas d’alerte réseau actuelle.

Le calcul du signal se poursuit localement pendant que la Station fonctionne. Les recommandations sont présentées dans Vigie à la lecture des données. Elles ne déclenchent ni courriel, ni modification automatique, ni intervention sur le matériel.
