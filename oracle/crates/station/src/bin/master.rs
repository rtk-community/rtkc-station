//! Station de RTK Community Master — édition professionnelle : plusieurs récepteurs et entrées de
//! secours, plusieurs casters, serveur TCP local, enregistrement, console complète.
// Hors essais, pas d'`unwrap()` : une donnée inattendue devient une erreur, pas une panique.
#![cfg_attr(not(test), deny(clippy::unwrap_used))]
fn main() -> anyhow::Result<()> {
    rtkc_station::main(station_core::Edition::Master, "rtkc-station-master")
}
