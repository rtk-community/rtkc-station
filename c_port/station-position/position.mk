# Station C : calcul de la position de la base (station-position/README.md ; propre au C, sans
# équivalent Rust). Inclus par le Makefile de c_port ; dossier de compilation propre (SPBUILD).
# Le calcul et son jugement sont les sources communes au hub et à la Station (c_port/leve), copiées par
# tools/socle_hub.py et jamais changées ici.
#   make station-position          essais et banc leve_seul
#   make test-station-position     essais, dans des disques en mémoire (dont un presque plein), puis une
#                                  journée simulée calculée par le programme lui-même
#   make normes-station-position   gcc-14 et clang 18 en -std=c23 -Werror, essais compris
#   make asan-station-position     ASan + UBSan (fuites comprises)
#   make valgrind-station-position valgrind
#   make fuzz-station-position     libFuzzer (clang) : chaque fichier lu, mémoire libre, demande et résultat
# Les objets entrent dans libstation_reseau.a : le paquet statique (musl) les compile aussi.

SPBUILD    ?= $(ST16BUILD)/position
# sp_calcul.c est à part : lui seul appelle les sources communes, et seul le programme l'appelle. Les fuzz
# des autres modules, qui compilent SRSRCS, n'en ont pas besoin.
SPCALCUL   := station-position/src/sp_calcul.c
SPSRCS     := $(filter-out $(SPCALCUL),$(wildcard station-position/src/*.c))
SPLEVE     := $(wildcard leve/*.c)
SPOBJS     := $(patsubst station-position/src/%.c,$(BUILD)/spobj/%.o,$(SPSRCS))
SPCOBJS    := $(BUILD)/spobj/sp_calcul.o $(patsubst leve/%.c,$(BUILD)/spobj/leve/%.o,$(SPLEVE))
SPLHDRS    := $(EHDRS) $(wildcard leve/*.h leve/*.def)
SPHDRS     := $(STHDRS) $(SPLHDRS) $(wildcard station-position/src/*.h station-position/tests/*.h)
SPTEST     := $(BUILD)/test_station_position
SPCTEST    := $(BUILD)/test_station_position_calcul
SPBANC     := $(BUILD)/leve-seul
SPLIBS     := -ljansson $(STLIBS)
# Lance un programme avec deux disques en mémoire, qui disparaissent avec lui.
SPLANCE    := sh station-position/banc/en-memoire.sh

$(SRLIB): $(SPOBJS) $(SPCOBJS)
SRSRCS     += $(SPSRCS)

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

$(SPTEST): $(BUILD)/sptobj/t_position.o $(SPOBJS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(STLIBS) $(LDLIBS) -o $@

$(SPCTEST) $(SPBANC): $(BUILD)/%: $(SPOBJS) $(SPCOBJS) $(STLIB) $(ELIB) $(LIB)
	$(CC) $(CFLAGS) $(LDFLAGS) $(filter-out $(SPOBJS) $(SPCOBJS) %.a,$^) $(SPOBJS) $(SPCOBJS) $(STLIB) $(ELIB) $(LIB) $(SPLIBS) $(LDLIBS) -o $@
$(SPCTEST): private override LDFLAGS += -Wl,--wrap=mh_survey_post_direct
$(SPCTEST): $(BUILD)/sptobj/t_calcul.o
$(SPBANC): $(BUILD)/sptobj/leve_seul.o

station-position: $(SPTEST) $(SPCTEST) $(SPBANC)

# $(call SPESSAIS,dossier[,lanceur]) : les deux programmes d'essai.
SPREF    := station-position/tests/ref/journee.json
SPESSAIS = $(SPLANCE) $(SPBUILD)/disque $(2) $(1)/test_station_position && \
           $(SPLANCE) $(SPBUILD)/disque $(2) $(1)/test_station_position_calcul $(SPREF)

test-station-position:
	$(MAKE) -s BUILD=$(SPBUILD) station-position
	$(call SPESSAIS,$(SPBUILD))
	$(MAKE) -s BUILD=$(SPBUILD) $(SPBUILD)/rtkc-station
	sh station-position/banc/journee.sh $(SPBUILD) $(SPBUILD)/disque 60

normes-station-position:
	@set -e; for cc in $(NORMES_CC); do \
	  echo "== station (position) : $$cc -std=c23"; \
	  $(MAKE) -s CC=$$cc BUILD=$(SPBUILD)/normes-$$cc station-position; \
	  $(call SPESSAIS,$(SPBUILD)/normes-$$cc); \
	done

asan-station-position:
	$(MAKE) -s BUILD=$(SPBUILD)/asan OPT="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" \
		LDFLAGS="-fsanitize=address,undefined" station-position
	export $(STRUN); $(call SPESSAIS,$(SPBUILD)/asan)

valgrind-station-position:
	@command -v valgrind >/dev/null || { echo "valgrind absent"; exit 1; }
	$(MAKE) -s BUILD=$(SPBUILD)/vg OPT="-O1 -g" station-position
	export ST_ESSAI_VALGRIND=1; $(call SPESSAIS,$(SPBUILD)/vg,valgrind -q --error-exitcode=99 --leak-check=full \
		--show-leak-kinds=all --errors-for-leak-kinds=all --child-silent-after-fork=yes)

fuzz-station-position:
	@mkdir -p $(SPBUILD)/fuzz
	@set -e; k=0; for c in rinex antennes orbites horloges biais meminfo groupe demande resultat stat; do \
	  clang $(FUZZ_FLAGS) -DFZ_CIBLE=$$k station-position/fuzz/fz_position.c $(SPSRCS) station/src/st_util.c station/src/st_json.c \
	    station/src/st_files.c $(ESRCS) $(SRCS) $(STLIBS) -lm -o $(SPBUILD)/fuzz/fz_$$c; \
	  mkdir -p $(SPBUILD)/fuzz/corpus-$$c; \
	  if ! FZ_POSITION=$(SPBUILD)/fuzz/travail-$$c $(SPBUILD)/fuzz/fz_$$c -max_total_time=$(FUZZ_SECONDS) -max_len=65536 \
	       -rss_limit_mb=2048 -artifact_prefix=$(SPBUILD)/fuzz/ -print_final_stats=1 $(SPBUILD)/fuzz/corpus-$$c \
	       station-position/fuzz/graines/$$c > $(SPBUILD)/fuzz/fz_$$c.log 2>&1; then \
	    tail -n 40 $(SPBUILD)/fuzz/fz_$$c.log; exit 1; fi; \
	  echo "fz_$$c : $$(grep -E '^stat::number_of_executed_units' $(SPBUILD)/fuzz/fz_$$c.log | tr -s ' ') ; aucun plantage en $(FUZZ_SECONDS) s"; \
	  k=$$((k+1)); \
	done

normes-station: normes-station-position
asan-station: asan-station-position
valgrind-station: valgrind-station-position
fuzz-station: fuzz-station-position
test-station: test-station-position
