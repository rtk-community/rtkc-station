//! Lecture du base64 quand le motif du refus est affiché ou journalisé.
//!
//! base64 0.23 écrit autrement un des motifs (dernier symbole invalide). La Station C et les relevés
//! de parité gardent le texte de base64 0.22 : on le rend ici, sans rien changer à ce qui est accepté.

use base64::{DecodeError, Engine};

/// Décode du base64 standard ; un refus garde le texte de base64 0.22.
pub(crate) fn decoder(texte: &str) -> anyhow::Result<Vec<u8>> {
    base64::engine::general_purpose::STANDARD
        .decode(texte)
        .map_err(|e| match e {
            DecodeError::InvalidLastSymbol { offset, symbol, .. } => {
                anyhow::anyhow!("Invalid last symbol {symbol}, offset {offset}.")
            }
            autre => autre.into(),
        })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn motifs_de_refus_inchanges() {
        assert_eq!(decoder("AAE=").unwrap(), [0, 1]);
        for (texte, motif) in [
            ("AAF=", "Invalid last symbol 70, offset 2."),
            ("AB==", "Invalid last symbol 66, offset 1."),
            ("A*E=", "Invalid symbol 42, offset 1."),
            ("AAE", "Invalid padding"),
            ("AAAAA", "Invalid input length: 5"),
        ] {
            assert_eq!(decoder(texte).unwrap_err().to_string(), motif, "{texte}");
        }
    }
}
