/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Rapport technique RTKC, format 1. Copie à l'identique de l'autre dépôt ; changer les deux.
 * Unités internes : secondes UTC, jours de 86400 s et Mo de 1048576 octets.
 */
#include "rapport_technique.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int essais;
#define CAS(x) do { assert(x); ++essais; } while (0)
int main(void)
{
	const char *const t[]={"test","ok"};
	CAS(rt_connu(t,2,"test",4)==t[0]);
	CAS(!rt_connu(t,2,"autre",5));
	CAS(!rt_connu(t,2,"testc",5));
	CAS(!rt_connu(t,2,"",0));
	CAS(!rt_connu(t,2,"test\0x",6));
	CAS(!rt_connu(t,2,"test",999999));
	CAS(!rt_connu(t,2,nullptr,4));
	char *s=nullptr;
	size_t n=0;
	FILE *f=open_memstream(&s,&n);
	CAS(f);
	rt_debut(f,false,"1.2.3",86400);
	rt_duree(f,3600); rt_texte(f,"\n");
	for (int k=0;k<RT_NB;k++) {
		rt_section(f,(enum rt_rubrique)k);
		if (!k)
			for (int j=0;j<RT_DIX;j++)
				rt_signe_ecrire(f,(enum rt_signe)j,(rt_niveau)(j%5));
	}
	rt_version(f,"6.12.34-prive");
	rt_texte(f," "); rt_nombre(f,12.25,0,100,1);
	rt_texte(f," "); rt_nombre(f,-1,0,100,0);
	rt_texte(f," "); rt_nombre(f,NAN,0,100,0);
	rt_texte(f," "); rt_nombre(f,INFINITY,0,100,0);
	rt_fin(f);
	CAS(!fclose(f));
	const char attendu[] =
		"RAPPORT TECHNIQUE RTKC\nformat : 1\nproduit : hub\nversion : 1.2.3\n"
		"établi le : 1970-01-02 00:00 UTC\npériode lue : 1,0 h\n\n== Signes ==\n"
		"[NON MESURÉ] mémoire\n  Évolution de la mémoire des programmes depuis leur dernière relance.\n"
		"[PAS ASSEZ DE DONNÉES] retards\n  Comparaison des délais récents avec les six jours précédents.\n"
		"[RIEN VU] reconnexions\n  Nombre de connexions par base sur les dernières 24 heures.\n"
		"[À SURVEILLER] redémarrages\n  Relances automatiques des programmes et redémarrages de la machine.\n"
		"[GRAVE] essais internes\n  Part des essais internes en échec sur les dernières 24 heures.\n"
		"[NON MESURÉ] machine\n  Pression sur la mémoire, température et bridage du processeur.\n"
		"[PAS ASSEZ DE DONNÉES] disque\n  Espace utilisé, évolution du remplissage et état des disques.\n"
		"[RIEN VU] horloge\n  Synchronisation de la dernière mesure et des mesures précédentes.\n"
		"[À SURVEILLER] files\n  Attente des traitements et pertes de messages du journal.\n"
		"[GRAVE] tâches\n  Fraîcheur des mesures, contrôle qualité, purge et sauvegarde.\n"
		"\n== Machine ==\n\n== Mémoire des programmes ==\n\n== Retards ==\n\n== Reconnexions ==\n"
		"\n== Redémarrages ==\n\n== Essais internes ==\n\n== Files et tâches ==\n"
		"\n== Disque et sauvegardes ==\n\n== Horloge ==\n\n== Erreurs comptées ==\n"
		"\n== Ce que ce fichier ne dit pas ==\n6.12.34 12,3 inconnu inconnu inconnu\nFIN DU RAPPORT\n";
	CAS(n==sizeof attendu-1 && !memcmp(s,attendu,n));
	free(s);
	const double bornes[][2]={{70,80},{80,92},{80,90},{5,20},{10,INFINITY},{3600,21600},{600,86400}};
	for (size_t i=0;i<sizeof bornes/sizeof bornes[0];++i) {
		double a=bornes[i][0],b=bornes[i][1];
		CAS(rt_seuil(a-0.01,a,b)==RT_RAS);
		CAS(rt_seuil(a,a,b)==RT_VEILLE);
		CAS(rt_seuil(a+0.01,a,b)==RT_VEILLE);
		if (isfinite(b)) {
			CAS(rt_seuil(b-0.01,a,b)==RT_VEILLE);
			CAS(rt_seuil(b,a,b)==RT_GRAVE);
			CAS(rt_seuil(b+0.01,a,b)==RT_GRAVE);
		}
	}
	CAS(rt_essais(10,19)==RT_COURT);
	CAS(rt_essais(1,20)==RT_VEILLE);
	CAS(rt_essais(4,20)==RT_GRAVE);
	CAS(rt_essais(0,0)==RT_ABSENT);
	CAS(rt_retard(2000,5,1000,24,true)==RT_COURT);
	CAS(rt_retard(2000,6,1000,23,true)==RT_COURT);
	CAS(rt_retard(1999,6,1000,24,true)==RT_RAS);
	CAS(rt_retard(2000,6,1000,24,true)==RT_VEILLE);
	CAS(rt_retard(599,6,300,24,false)==RT_RAS);
	CAS(rt_retard(600,6,300,24,false)==RT_VEILLE);
	CAS(rt_retard(2499,6,500,24,false)==RT_VEILLE);
	CAS(rt_retard(2500,6,500,24,true)==RT_GRAVE);
	CAS(rt_redemarrages(23,3,3,3)==RT_COURT);
	CAS(rt_redemarrages(24,2,2,2)==RT_RAS);
	CAS(rt_redemarrages(24,3,2,2)==RT_VEILLE);
	CAS(rt_redemarrages(24,2,3,3)==RT_GRAVE);
	CAS(rt_reprise(4,0,true,300).autres==1);
	CAS(rt_reprise(1,4,true,301).automatiques==3);
	CAS(rt_reprise(1,4,true,301).machine==1);
	CAS(!rt_reprise(4,0,true,300).machine);
	rt_point v[25];
	for (int i=0;i<25;i++)
		v[i]=(rt_point){i*7200.0,300+2.5*i};
	CAS(rt_pente(v,0,50,500).niveau==RT_ABSENT);
	CAS(rt_pente(v,24,50,500).niveau==RT_COURT);
	CAS(rt_pente(v,25,50,571).niveau==RT_VEILLE);
	CAS(rt_pente(v,25,50,569).niveau==RT_GRAVE);
	CAS(rt_pente(v+12,13,50,569).niveau==RT_COURT);
	for (int i=0;i<25;i++)
		v[i].y=300+5.0*(i>12?12:i);
	CAS(rt_pente(v,25,50,500).niveau==RT_RAS);
	for (int i=0;i<25;i++)
		v[i].y=i%2 ? 200:300+5.0*i;
	CAS(rt_pente(v,25,50,500).niveau==RT_RAS);
	rt_point disque[]={{0,5},{259200,65}};
	double d;
	CAS(rt_disque(disque,2,&d)==RT_GRAVE);
	disque[1].y=50;
	CAS(rt_disque(disque,2,&d)==RT_VEILLE);
	disque[1].t--;
	CAS(rt_disque(disque,2,&d)==RT_RAS);
	disque[1].y=90;
	CAS(rt_disque(disque,2,&d)==RT_GRAVE);
	disque[1].y=NAN;
	CAS(rt_disque(disque,2,&d)==RT_ABSENT);
	printf("Rapport commun : %d contrôles, 0 écart\n",essais);
	return 0;
}
