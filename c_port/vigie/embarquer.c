/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2024-2026 Jean-Charles Lavaux */
/*
 * Outil de construction : écrit sur la sortie standard un fichier C qui contient les fichiers de
 * l'interface Vigie (vigie_fichiers.h), pour les intégrer au programme sans #embed.
 *
 *   embarquer TABLE nom:type:chemin [nom:type:chemin…] > fichier.c
 *
 * TABLE : nom de la table produite (identifiant C) ; la taille est TABLE_n.
 * nom   : chemin servi sous /vigie/ ; lettres, chiffres, « . », « - », « _ » et « / » entre deux
 *         noms ; ni « .. », ni « / » en tête ou en fin, ni deux fois le même nom.
 * type  : type MIME servi (caractères imprimables, sans « " » ni « \ »).
 * Un fichier illisible, vide ou de plus de 16 Mio arrête tout (code 1), sans rien écrire de partiel
 * qui puisse passer pour bon : la sortie se termine par une ligne de contrôle que le compilateur
 * exige (TABLE_n), absente si l'outil s'est arrêté avant.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAILLE_MAX ((size_t)16 << 20)

static bool identifiant(const char *s)
{
	if (!*s || (*s >= '0' && *s <= '9'))
		return false;
	for (; *s; s++)
		if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_'))
			return false;
	return true;
}

/* Nom servi : morceaux non vides séparés par « / », sans « . » ni « .. » seuls. */
static bool nom_sur(const char *s, size_t n)
{
	if (n == 0 || s[0] == '/' || s[n - 1] == '/')
		return false;
	size_t debut = 0;
	for (size_t i = 0; i <= n; i++) {
		if (i == n || s[i] == '/') {
			size_t l = i - debut;
			if (l == 0 || (l == 1 && s[debut] == '.') || (l == 2 && s[debut] == '.' && s[debut + 1] == '.'))
				return false;
			debut = i + 1;
			continue;
		}
		char c = s[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
		      c == '_'))
			return false;
	}
	return true;
}

static bool type_sur(const char *s, size_t n)
{
	if (n == 0)
		return false;
	for (size_t i = 0; i < n; i++)
		if (s[i] < 0x20 || s[i] > 0x7E || s[i] == '"' || s[i] == '\\')
			return false;
	return true;
}

static unsigned char *lire(const char *chemin, size_t *taille)
{
	FILE *f = fopen(chemin, "rb");
	if (!f) {
		fprintf(stderr, "embarquer : %s : %s\n", chemin, strerror(errno));
		return nullptr;
	}
	unsigned char *d = malloc(TAILLE_MAX + 1);
	size_t n = d ? fread(d, 1, TAILLE_MAX + 1, f) : 0;
	bool mauvais = !d || ferror(f) != 0;
	fclose(f);
	if (mauvais || n == 0 || n > TAILLE_MAX) {
		fprintf(stderr, "embarquer : %s : %s\n", chemin,
			!d ? "mémoire" : mauvais ? "lecture impossible" : n == 0 ? "fichier vide" : "plus de 16 Mio");
		free(d);
		return nullptr;
	}
	*taille = n;
	return d;
}

int main(int argc, char **argv)
{
	if (argc < 3 || !identifiant(argv[1])) {
		fprintf(stderr, "usage : embarquer TABLE nom:type:chemin [nom:type:chemin…]\n");
		return 2;
	}
	const char *table = argv[1];
	size_t nf = (size_t)argc - 2;
	/* Contrôle de tous les arguments avant d'écrire quoi que ce soit. */
	for (size_t i = 0; i < nf; i++) {
		const char *a = argv[i + 2];
		const char *p1 = strchr(a, ':');
		const char *p2 = p1 ? strchr(p1 + 1, ':') : nullptr;
		if (!p1 || !p2 || !nom_sur(a, (size_t)(p1 - a)) || !type_sur(p1 + 1, (size_t)(p2 - p1 - 1)) || !p2[1]) {
			fprintf(stderr, "embarquer : argument refusé : %s\n", a);
			return 2;
		}
		for (size_t j = 0; j < i; j++) {
			const char *b = argv[j + 2];
			const char *q1 = strchr(b, ':');
			if ((size_t)(q1 - b) == (size_t)(p1 - a) && !memcmp(a, b, (size_t)(p1 - a))) {
				fprintf(stderr, "embarquer : nom en double : %.*s\n", (int)(p1 - a), a);
				return 2;
			}
		}
	}
	printf("/* Produit par c_port/vigie/embarquer.c : NE PAS MODIFIER À LA MAIN. */\n"
	       "#include \"vigie_fichiers.h\"\n\n");
	for (size_t i = 0; i < nf; i++) {
		const char *chemin = strchr(strchr(argv[i + 2], ':') + 1, ':') + 1;
		size_t n = 0;
		unsigned char *d = lire(chemin, &n);
		if (!d)
			return 1;
		printf("static const unsigned char f%zu[%zu] = {", i, n);
		for (size_t k = 0; k < n; k++)
			printf("%s%u", k % 24 ? "," : (k ? ",\n" : "\n"), (unsigned)d[k]);
		printf("\n};\n");
		free(d);
	}
	printf("\nconst vg_fichier %s[] = {\n", table);
	for (size_t i = 0; i < nf; i++) {
		const char *a = argv[i + 2];
		const char *p1 = strchr(a, ':');
		const char *p2 = strchr(p1 + 1, ':');
		printf("\t{\"%.*s\", \"%.*s\", f%zu, sizeof f%zu},\n", (int)(p1 - a), a, (int)(p2 - p1 - 1), p1 + 1, i, i);
	}
	printf("};\nconst size_t %s_n = sizeof %s / sizeof %s[0];\n", table, table, table);
	if (fflush(stdout) != 0 || ferror(stdout)) {
		fprintf(stderr, "embarquer : écriture impossible\n");
		return 1;
	}
	return 0;
}
