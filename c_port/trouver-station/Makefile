# SPDX-License-Identifier: AGPL-3.0-or-later
# Programme « Trouver ma Station » (LISEZMOI.md).
#   make            programme de cette machine
#   make essais     gcc-14 et clang-18, ASan/UBSan, essais dans des réseaux isolés (root : ip netns)
#   make valgrind   mêmes essais sous valgrind         make fuzz   FUZZ_SECONDS par cible
#   make livraison  Windows, macOS et Linux depuis une machine Linux ; ZIG=<zig 0.14.1> (livraison/zig.txt)
ifeq ($(origin CC),default)
CC := gcc-14
endif
B ?= build
ZIG ?= zig
VERSION ?= développement
FUZZ_SECONDS ?= 30
STATION ?=
NORME := -std=c23 -Wall -Wextra -Wpedantic -Werror
SRC := src/ts_main.c src/ts_logique.c src/ts_systeme.c
DEP := $(SRC) src/ts.h $(B)/ts_page.h Makefile
LINUX := -D_GNU_SOURCE
SAN := -g -O1 -fno-sanitize-recover=all

.PHONY: tout essais normes asan valgrind fuzz livraison
tout: $(B)/trouver-ma-station
$(B)/trouver-ma-station: $(DEP)
	$(CC) $(NORME) $(LINUX) -O2 -I$(B) $(SRC) -o $@
$(B)/ts_page.h: src/page.html ressources.py licences/zig.txt licences/mingw-w64.txt ../station-paquet/licences/musl.txt ../../LICENSE
	mkdir -p $(B)
	python3 -I ressources.py "$(VERSION)" $@

normes: $(DEP)
	gcc-14 $(NORME) $(LINUX) -O2 -I$(B) $(SRC) -o $(B)/ts-gcc14
	clang-18 $(NORME) $(LINUX) -O2 -I$(B) $(SRC) -o $(B)/ts-clang18
asan: $(DEP) essais/t_logique.c
	clang-18 $(NORME) $(LINUX) $(SAN) -fsanitize=address,undefined -I$(B) $(SRC) -o $(B)/ts-asan
	clang-18 $(NORME) $(LINUX) $(SAN) -fsanitize=address,undefined -Isrc essais/t_logique.c src/ts_logique.c -o $(B)/t_logique
	$(B)/t_logique
essais: normes asan
	python3 -I essais/essai.py $(B)/ts-asan $(if $(STATION),--station $(STATION))
valgrind: normes
	python3 -I essais/essai.py $(B)/ts-gcc14 --lance "valgrind -q --error-exitcode=99 --leak-check=full --show-leak-kinds=definite,indirect"
fuzz: $(DEP) essais/f_reseau.c essais/f_page.c
	clang-18 $(NORME) $(LINUX) $(SAN) -fsanitize=fuzzer,address,undefined -Isrc essais/f_reseau.c src/ts_logique.c -o $(B)/f_reseau
	clang-18 $(NORME) $(LINUX) $(SAN) -fsanitize=fuzzer,address,undefined -Isrc -I$(B) essais/f_page.c src/ts_logique.c -o $(B)/f_page
	$(B)/f_reseau -artifact_prefix=$(B)/ -max_total_time=$(FUZZ_SECONDS) -max_len=4096
	$(B)/f_page -artifact_prefix=$(B)/ -max_total_time=$(FUZZ_SECONDS) -max_len=4096

WIN := -Wl,--subsystem,windows
WINL := -lws2_32 -liphlpapi -lbcrypt -lshell32 -lole32 -luuid -luser32
livraison: $(DEP) src/windows.rc src/windows.manifest
	test "$$($(ZIG) version)" = 0.14.1
	rm -rf $(B)/livraison $(B)/programmes
	mkdir -p $(B)/programmes
	set -e; for a in x86_64 aarch64; do p=$(B)/programmes; \
	  $(ZIG) cc -target $$a-linux-musl $(NORME) $(LINUX) -Os -s -static -I$(B) $(SRC) -o $$p/linux-$$a; \
	  $(ZIG) cc -target $$a-windows.win10-gnu $(NORME) $(WIN) -Os -s -I$(B) $(SRC) src/windows.rc $(WINL) -o $$p/windows-$$a.exe; \
	  $(ZIG) cc -target $$a-macos.11.0 $(NORME) -Os -s -I$(B) $(SRC) -o $$p/macos-$$a; \
	done
	python3 -I livraison/assembler.py $(B)/programmes $(B)/livraison
