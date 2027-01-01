# SPDX-License-Identifier: AGPL-3.0-or-later
# Options communes au paquet livré et aux calculs de parité du même paquet.
options_musl() {
  PROTECTION="-fstack-protector-strong -ftrivial-auto-var-init=zero -fPIE"
  case "$1" in
    x86_64) PROTECTION+=" -fstack-clash-protection -fcf-protection=full" ;;
    aarch64) PROTECTION+=" -fstack-clash-protection -mbranch-protection=standard" ;;
    armv7) ;; # clang 18 ne propose pas ces deux options sur ARM 32 bits.
    *) echo "architecture inconnue : $1" >&2; return 2 ;;
  esac
  LIEN="-fuse-ld=lld -Wl,-z,relro,-z,now,-z,noexecstack"
}
