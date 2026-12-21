//! Copie de crates/station-core/src/receiver_job.rs et archive_dir.rs dans OUT_DIR, sans les
//! commentaires de module `//!` (refusés par `include!`) : l'oracle les compile tels quels, dans
//! un module dont un enfant (src/rj.rs, `acces`) atteint les fonctions privées. Rien d'autre
//! n'est changé.
fn main() {
    let out = std::path::PathBuf::from(std::env::var_os("OUT_DIR").unwrap());
    for f in ["receiver_job.rs", "archive_dir.rs"] {
        let src = format!("../../oracle/crates/station-core/src/{f}");
        println!("cargo:rerun-if-changed={src}");
        let text = std::fs::read_to_string(&src).unwrap();
        let kept: Vec<&str> = text.lines().filter(|l| !l.starts_with("//!")).collect();
        std::fs::write(out.join(f), kept.join("\n") + "\n").unwrap();
    }
}
