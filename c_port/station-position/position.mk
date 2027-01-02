# Station C : calcul de la position de la base (station-position/README.md ; propre au C, sans
# équivalent Rust). Inclus par le Makefile de c_port ; dossier de compilation propre (SPBUILD).
# Aussi : suivi gardé sur la carte (sp_etat.c) et téléchargement des données précises (sp_produits.c), sans réseau extérieur dans les essais.
# Le calcul et son jugement sont les sources communes au hub et à la Station (c_port/leve), copiées par
# tools/socle_hub.py et jamais changées ici.
#   make station-position          essais et banc leve_seul
#   make test-station-position     essais, dans des disques en mémoire (dont un presque plein), puis une
#                                  journée simulée calculée par le programme lui-même
#   make normes-station-position   gcc-14 et clang 18 en -std=c23 -Werror, essais compris
#   make asan-station-position     ASan + UBSan (fuites comprises)
#   make valgrind-station-position valgrind
#   make fuzz-station-position     libFuzzer (clang) : chaque fichier lu, mémoire libre, demande et résultat,
#                                  état gardé, en-têtes des serveurs
# Les objets entrent dans libstation_reseau.a : le paquet statique (musl) les compile aussi.

SPBUILD    ?= $(ST16BUILD)/position
# sp_calcul.c est à part : lui seul appelle les sources communes, et seul le programme l'appelle. Les fuzz
# des autres modules, qui compilent SRSRCS, n'en ont pas besoin ; ceux qui compilent l'API ajoutent le service et le calcul (SPFUZZ).
SPCALCUL   := station-position/src/sp_calcul.c
# Le service et la préparation des fichiers pour PRIDE : seul le programme les appelle, et ils s'appuient sur
# PRIDE, les téléchargements et le jugement.
SPSVC      := station-position/src/sp_service.c station-position/src/sp_second.c station-position/src/sp_veille.c station-position/src/sp_extrait.c station-position/src/sp_envoi.c station-position/src/sp_crx.c
SPSRCS     := $(filter-out $(SPCALCUL) $(SPSVC),$(wildcard station-position/src/*.c))
SPLEVE     := $(wildcard leve/*.c)
SPOBJS     := $(patsubst station-position/src/%.c,$(BUILD)/spobj/%.o,$(SPSRCS))
SPSVCOBJS  := $(patsubst station-position/src/%.c,$(BUILD)/spobj/%.o,$(SPSVC))
SPCOBJS    := $(BUILD)/spobj/sp_calcul.o $(patsubst leve/%.c,$(BUILD)/spobj/leve/%.o,$(SPLEVE))
SPFUZZ     := $(SPSVC) $(SPCOBJS)
SPLHDRS    := $(EHDRS) $(wildcard leve/*.h leve/*.def)
SPHDRS     := $(STHDRS) $(SPLHDRS) $(wildcard station-position/src/*.h station-position/tests/*.h)
SPTEST     := $(BUILD)/test_station_position
SPCTEST    := $(BUILD)/test_station_position_calcul
SPBANC     := $(BUILD)/leve-seul
SPLIBS     := -ljansson $(STLIBS)
# Suivi du calcul, puis téléchargements : le client HTTP de la Station face à un serveur HTTPS local.
SPTSUIVI   := $(BUILD)/test_station_suivi
SPTPROD    := $(BUILD)/test_station_produits
SPNETC     := $(addprefix $(BUILD)/srobj/,st_netc.o st_resolve.o st_uiauth.o st_mail.o st_monitor.o)
SPNETLIBS  := -levent_extra -levent_openssl -levent_core -lssl
# Le reste de station-position se lie sans client HTTP.
SPSANSNET  := $(filter-out %/sp_produits.o,$(SPOBJS))
# Lance un programme avec deux disques en mémoire, qui disparaissent avec lui.
SPLANCE    := sh station-position/banc/en-memoire.sh
# Les téléchargements s'essaient en plus dans un réseau privé : 127.0.0.1 seulement, rien ne peut sortir.
SPSANSRES  := unshare -rn python3 -I station-miseenroute/banc/sans-reseau

$(SRLIB): $(SPOBJS) $(SPCOBJS) $(SPSVCOBJS)
SRSRCS     += $(SPSRCS)
fuzz-station-reseau fuzz-station-antennes fuzz-station-appairage fuzz-station-cli fuzz-station-diag fuzz-station-majour fuzz-station-miseenroute: $(SPCOBJS)

.PHONY: station-position test-station-position normes-station-position asan-station-position \
        valgrind-station-position fuzz-station-position

$(BUILD)/spobj/%.o: station-position/src/%.c $(SPHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/sptobj/%.o: station-position/tests/%.c $(SPHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Sources communes, telles quelles : POSIX, sans extension de la libc. Seule la réserve du disque est celle
# de la Station (sp_reserve.h) au lieu de celle du hub.
$(BUILD)/spobj/leve/%.o: leve/%.c $(SPLHDRS) station-position/src/sp_reserve.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -include station-position/src/sp_reserve.h -c $< -o $@

$(BUILD)/sptobj/%.o: station-position/banc/%.c $(SPHDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(SPTEST): $(BUILD)/sptobj/t_position.o $(SPSANSNET) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(STLIBS) $(LDLIBS) -o $@

$(SPCTEST) $(SPBANC): $(BUILD)/%: $(SPSANSNET) $(SPCOBJS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(filter-out $(SPSANSNET) $(SPCOBJS) %.a,$^) $(SPSANSNET) $(SPCOBJS) $(STLIB) $(ELIB) $(LIB) $(SPLIBS) $(LDLIBS) -o $@
$(SPCTEST): private override LDFLAGS += -Wl,--wrap=mh_survey_post_direct
$(SPCTEST): $(BUILD)/sptobj/t_calcul.o
$(SPBANC): $(BUILD)/sptobj/leve_seul.o
$(SPTSUIVI): $(BUILD)/sptobj/t_suivi.o $(SPSANSNET) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(STLIBS) $(LDLIBS) -o $@


$(SPTPROD): $(BUILD)/sptobj/t_produits.o $(SPOBJS) $(SPNETC) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(SPNETLIBS) $(STLIBS) $(LDLIBS) -o $@

# Le service mené pas à pas : même édition de liens que le programme.
SPTSVC     := $(BUILD)/service-essai
$(SPTSVC): $(BUILD)/sptobj/service_essai.o $(SRLIB) $(SRBIN_LIBS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(SRLIB) $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) -lpthread $(LDLIBS) -o $@

# L'envoi au hub mené pas à pas, face à un faux hub.
SPTENVOI   := $(BUILD)/envoi-essai
$(SPTENVOI): $(BUILD)/sptobj/envoi_essai.o $(SRLIB) $(SRBIN_LIBS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(SRLIB) $(SRBIN_LIBS) $(SRLIB) $(STLIB) $(ELIB) $(LIB) $(SRLIBS) -lpthread $(LDLIBS) -o $@

# Compression et décompression d'un bloc du moteur, pour comparer la décompression ligne à ligne.
SPTCRX     := $(BUILD)/crx-essai
$(SPTCRX): $(BUILD)/sptobj/crx_essai.o $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(STLIBS) $(LDLIBS) -o $@

station-position: $(SPTCRX) $(SPTENVOI) $(SPTSVC) $(SPTEST) $(SPCTEST) $(SPBANC) $(SPTSUIVI) $(SPTPROD)

# $(call SPESSAIS,dossier[,lanceur]) : les deux programmes d'essai.
SPREF    := station-position/tests/ref/journee.json
SPESSAIS = $(SPLANCE) $(SPBUILD)/disque $(2) $(1)/test_station_position && \
           $(SPLANCE) $(SPBUILD)/disque $(2) $(1)/test_station_position_calcul $(SPREF)

# $(call SPSERVICE,dossier) : le service, de l'attente au contrôle par PRIDE (127.0.0.1 seulement).
SPSERVICE = $(SPSANSRES) python3 -I station-position/banc/service.py $(1)/service-essai $(1)/rtkc-station
# $(call SPENVOI,dossier[,lanceur])
SPENVOI = $(SPSANSRES) python3 -I station-position/banc/envoi.py $(1)/envoi-essai

test-station-position:
	# Seuil d'accord avec PRIDE : celui de l'épreuve, partout dans le programme.
	python3 -I station-position/banc/seuil.py
	# Interrupteurs : niveau 2 sans seuil éprouvé ne se construit pas ; les trois autres combinaisons, oui.
	@mkdir -p $(SPBUILD)
	! printf '#include "station/st_service.h"\n' | $(CC) -std=$(CSTD) -Iinclude -fsyntax-only -DST_LEVE_NIVEAU=2 -DST_PRIDE_EPROUVE=0 -x c - 2>$(SPBUILD).interrupteurs
	grep -q 'niveau 2 sans seuil' $(SPBUILD).interrupteurs
	for d in '-DST_LEVE_NIVEAU=3 -DST_PRIDE_EPROUVE=0' '-DST_LEVE_NIVEAU=3 -DST_PRIDE_EPROUVE=1' '-DST_LEVE_NIVEAU=2 -DST_PRIDE_EPROUVE=1'; do \
	  printf '#include "station/st_service.h"\n' | $(CC) -std=$(CSTD) -Iinclude -fsyntax-only $$d -x c - || exit 1; \
	done
	$(MAKE) -s BUILD=$(SPBUILD) station-position $(SPBUILD)/rtkc-station
	$(call SPSERVICE,$(SPBUILD))
	# Envoi au hub : contrat 24, faux hub.
	$(call SPENVOI,$(SPBUILD))
	# Extrait à 30 s : mêmes époques et même position qu'un fichier à 30 s.
	python3 -I station-position/banc/extrait.py $(SPBUILD)/rtkc-station $(SPBUILD)/leve-seul $(SPBUILD)/crx-essai
	# Appliquer : la Station publiée (3/1) le refuse, comme une Station 3/0 ; construite après l'épreuve du levé
	# (2/1), elle l'écrit et la remet.
	$(MAKE) -s BUILD=$(SPBUILD)/niveau2 OPT="-O2 -DST_LEVE_NIVEAU=2 -DST_PRIDE_EPROUVE=1" $(SPBUILD)/niveau2/rtkc-station
	$(MAKE) -s BUILD=$(SPBUILD)/sans-seuil OPT="-O2 -DST_LEVE_NIVEAU=3 -DST_PRIDE_EPROUVE=0" $(SPBUILD)/sans-seuil/rtkc-station
	$(SPSANSRES) python3 -I station-position/banc/appliquer.py $(SPBUILD)/rtkc-station $(SPBUILD)/niveau2/rtkc-station
	$(SPSANSRES) python3 -I station-position/banc/appliquer.py $(SPBUILD)/sans-seuil/rtkc-station $(SPBUILD)/niveau2/rtkc-station
	$(call SPESSAIS,$(SPBUILD))
	$(SPLANCE) $(SPBUILD)/disque $(SPBUILD)/test_station_suivi
	$(SPSANSRES) $(SPLANCE) $(SPBUILD)/disque $(SPBUILD)/test_station_produits
	$(MAKE) -s BUILD=$(SPBUILD) $(SPBUILD)/rtkc-station
	sh station-position/banc/journee.sh $(SPBUILD) $(SPBUILD)/disque 60

normes-station-position:
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (position) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SPBUILD)/normes-$$cc station-position; \
	  $(call SPESSAIS,$(SPBUILD)/normes-$$cc); \
	  $(SPLANCE) $(SPBUILD)/disque $(SPBUILD)/normes-$$cc/test_station_suivi; \
	  $(MAKE) -s CC=$$cc BUILD=$(SPBUILD)/normes-$$cc $(SPBUILD)/normes-$$cc/rtkc-station; \
	  $(call SPSERVICE,$(SPBUILD)/normes-$$cc); \
	  $(call SPENVOI,$(SPBUILD)/normes-$$cc); \
	  $(SPSANSRES) $(SPLANCE) $(SPBUILD)/disque $(SPBUILD)/normes-$$cc/test_station_produits; \
	done

asan-station-position:
	$(MAKE) -s BUILD=$(SPBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-position
	export $(STRUN); $(call SPESSAIS,$(SPBUILD)/asan)
	$(STRUN) $(SPLANCE) $(SPBUILD)/disque $(SPBUILD)/asan/test_station_suivi
	$(MAKE) -s BUILD=$(SPBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" $(SPBUILD)/asan/rtkc-station
	export $(STRUN); $(call SPSERVICE,$(SPBUILD)/asan) && $(call SPENVOI,$(SPBUILD)/asan)
	$(STRUN) $(SPSANSRES) $(SPLANCE) $(SPBUILD)/disque $(SPBUILD)/asan/test_station_produits

valgrind-station-position:
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SPBUILD)/vg OPT="-O1 -g" station-position
	export ST_ESSAI_VALGRIND=1; $(call SPESSAIS,$(SPBUILD)/vg,valgrind -q --error-exitcode=99 --leak-check=full \
		--show-leak-kinds=all --errors-for-leak-kinds=all --child-silent-after-fork=yes)
	$(SPLANCE) $(SPBUILD)/disque valgrind -q --error-exitcode=99 --leak-check=full \
		--show-leak-kinds=all --errors-for-leak-kinds=all $(SPBUILD)/vg/test_station_suivi
	$(MAKE) -s BUILD=$(SPBUILD)/vg OPT="-O1 -g" $(SPBUILD)/vg/rtkc-station
	SERVICE_LANCEUR="valgrind -q --error-exitcode=99 --leak-check=full --errors-for-leak-kinds=definite,indirect \
		--child-silent-after-fork=yes --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp" $(call SPSERVICE,$(SPBUILD)/vg)
	ENVOI_LANCEUR="valgrind -q --error-exitcode=99 --leak-check=full --errors-for-leak-kinds=definite,indirect \
		--suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp" $(call SPENVOI,$(SPBUILD)/vg)
	ST_ESSAI_VALGRIND=1 $(SPSANSRES) $(SPLANCE) $(SPBUILD)/disque valgrind -q --error-exitcode=99 --leak-check=full \
		--show-leak-kinds=all --errors-for-leak-kinds=all --suppressions=$(CURDIR)/station-reseau/banc/valgrind.supp \
		$(SPBUILD)/vg/test_station_produits

fuzz-station-position:
	@mkdir -p $(SPBUILD)/fuzz
	@set -e; k=0; for c in rinex antennes orbites horloges biais meminfo groupe demande resultat stat etat entetes; do \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-position/fuzz/fz_position.c $(SPSRCS) $(SPNETC:$(BUILD)/srobj/%.o=station-reseau/src/%.c) \
	    $(STSRCS) $(ESRCS) $(SRCS) $(SPNETLIBS) $(STLIBS) -lm -o $(SPBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SPBUILD)/fuzz/corpus-$$c; \
	  if ! FZ_POSITION=$(SPBUILD)/fuzz/travail-$$c $(SPBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=65536 \
	       -rss_limit_mb=2048 -artifact_prefix=$(SPBUILD)/fuzz/ -print_final_stats=1 $(SPBUILD)/fuzz/corpus-$$c \
	       station-position/fuzz/graines/$$c > $(SPBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SPBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SPBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	  k=$$((k+1)); \
	done
	@set -e; \
	clang $(FUZZ_FLAGS) station-position/fuzz/fz_second.c station-position/src/sp_second.c $(PRSRCS) $(STSRCS) $(ESRCS) $(SRCS) $(STLIBS) -lz -lm \
	  -o $(SPBUILD)/fuzz/fz_second; \
	mkdir -p $(SPBUILD)/fuzz/corpus-second; \
	if ! FZ_POSITION=$(SPBUILD)/fuzz/travail-second $(SPBUILD)/fuzz/fz_second -max_total_time=$(FUZZ_SECONDS) -max_len=65536 \
	     -rss_limit_mb=2048 -artifact_prefix=$(SPBUILD)/fuzz/ -print_final_stats=1 $(SPBUILD)/fuzz/corpus-second \
	     station-position/fuzz/graines/second > $(SPBUILD)/fuzz/fz_second.log 2>&1; then \
	  tail -n 40 $(SPBUILD)/fuzz/fz_second.log; exit 1; fi; \
	echo "fz_second : $$(grep -E '^stat::number_of_executed_units' $(SPBUILD)/fuzz/fz_second.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"
	@set -e; \
	clang $(FUZZ_FLAGS) station-position/fuzz/fz_crx.c station-position/src/sp_crx.c $(ESRCS) $(SRCS) $(STLIBS) -lm -o $(SPBUILD)/fuzz/fz_crx; \
	mkdir -p $(SPBUILD)/fuzz/corpus-crx; \
	if ! $(SPBUILD)/fuzz/fz_crx -max_total_time=$(FUZZ_SECONDS) -max_len=65536 -rss_limit_mb=2048 -artifact_prefix=$(SPBUILD)/fuzz/ \
	     -print_final_stats=1 $(SPBUILD)/fuzz/corpus-crx station-position/fuzz/graines/crx > $(SPBUILD)/fuzz/fz_crx.log 2>&1; then \
	  tail -n 40 $(SPBUILD)/fuzz/fz_crx.log; exit 1; fi; \
	echo "fz_crx : $$(grep -E '^stat::number_of_executed_units' $(SPBUILD)/fuzz/fz_crx.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"

normes-station: normes-station-position
asan-station: asan-station-position
valgrind-station: valgrind-station-position
fuzz-station: fuzz-station-position
test-station: test-station-position
