//! Station de RTK Community — édition conviviale : un récepteur, un caster, une interface simple.
// Hors essais, pas d'`unwrap()` : une donnée inattendue devient une erreur, pas une panique.
#![cfg_attr(not(test), deny(clippy::unwrap_used))]
fn main() -> anyhow::Result<()> {
    rtkc_station::main(station_core::Edition::Station, "rtkc-station")
}
