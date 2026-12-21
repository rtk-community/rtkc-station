//! Recherche LAMBDA sur les cas publics d’un agent.
//!
//! Neuf problèmes réels de dimension 12 (doubles différences tirées de données GNSS publiques),
//! qui épuisaient le budget de 100 000 nœuds de l'ancien solveur d’un agent avant sa correction
//! du 30/10 (rayon resserré sur le coût du second candidat). Les coûts attendus des deux meilleurs
//! candidats viennent de MLAMBDA (RTKLIB), indépendant de notre code. Notre recherche resserre
//! déjà le rayon de cette façon (comme RTKLIB) : ces cas vérifient qu'elle trouve les mêmes deux
//! meilleurs candidats, au même coût, bien avant la limite.

use gnss_engine::lambda::{lambda_with, MAX_SEARCH_ITER};
use nalgebra::{DMatrix, DVector};

struct Cas {
    id: String,
    a: DVector<f64>,
    q: DMatrix<f64>,
    ratio_min: f64,
    cout_meilleur: f64,
    cout_second: f64,
}

fn cas() -> Vec<Cas> {
    let texte = include_str!("data/lambda-public-externe.json");
    let v: serde_json::Value = serde_json::from_str(texte).expect("JSON des cas");
    let nombres = |x: &serde_json::Value| -> Vec<f64> {
        x.as_array()
            .unwrap()
            .iter()
            .map(|e| e.as_f64().unwrap())
            .collect()
    };
    v["cases"]
        .as_array()
        .unwrap()
        .iter()
        .map(|c| {
            let a = nombres(&c["a"]);
            let n = a.len();
            let lignes: Vec<Vec<f64>> = c["q"].as_array().unwrap().iter().map(nombres).collect();
            assert_eq!(lignes.len(), n);
            Cas {
                id: c["id"].as_str().unwrap().to_string(),
                a: DVector::from_vec(a),
                q: DMatrix::from_fn(n, n, |i, j| lignes[i][j]),
                ratio_min: c["ratio_min"].as_f64().unwrap(),
                cout_meilleur: c["cost_best"].as_f64().unwrap(),
                cout_second: c["cost_second"].as_f64().unwrap(),
            }
        })
        .collect()
}

/// (â − z)ᵀ Q⁻¹ (â − z), calculé à part (Cholesky de Q), sans le code de la recherche.
fn cout(a: &DVector<f64>, q: &DMatrix<f64>, z: &DVector<f64>) -> f64 {
    let e = a - z;
    let ch = q.clone().cholesky().expect("Q définie positive");
    e.dot(&ch.solve(&e))
}

fn proche(x: f64, attendu: f64) -> bool {
    (x - attendu).abs() <= 1e-7 * (1.0 + attendu.abs())
}

#[test]
fn memes_deux_meilleurs_que_mlambda() {
    let tous = cas();
    assert_eq!(tous.len(), 9);
    for c in &tous {
        let (cands, dists, complete) =
            lambda_with(&c.a, &c.q, 2, MAX_SEARCH_ITER).expect("décorrélation");
        assert!(complete, "{} : recherche incomplète", c.id);
        assert_eq!(cands.len(), 2, "{}", c.id);
        assert!(
            proche(dists[0], c.cout_meilleur),
            "{} : meilleur {} attendu {}",
            c.id,
            dists[0],
            c.cout_meilleur
        );
        assert!(
            proche(dists[1], c.cout_second),
            "{} : second {} attendu {}",
            c.id,
            dists[1],
            c.cout_second
        );
        // Les candidats rendus ont bien ces coûts dans l'espace d'origine.
        assert!(
            proche(cout(&c.a, &c.q, &cands[0]), c.cout_meilleur),
            "{}",
            c.id
        );
        assert!(
            proche(cout(&c.a, &c.q, &cands[1]), c.cout_second),
            "{}",
            c.id
        );
        assert_ne!(cands[0], cands[1], "{}", c.id);
        // Rapport largement au-dessus du seuil : ce sont des fixations légitimes.
        assert!(dists[1] / dists[0] >= c.ratio_min, "{}", c.id);
    }
}

/// Pas de budget juste : chaque cas se termine en moins de 10 000 pas (le solveur corrigé de
/// un agent annonce de 719 à 2 673 nœuds ; l'ancien dépassait 100 000).
#[test]
fn recherche_courte() {
    for c in &cas() {
        let (_, _, complete) = lambda_with(&c.a, &c.q, 2, 10_000).expect("décorrélation");
        assert!(complete, "{} : plus de 10 000 pas", c.id);
        // Nombre de pas juste suffisant (affiché avec --nocapture).
        let (mut bas, mut haut) = (1usize, 10_000usize);
        while bas < haut {
            let mi = (bas + haut) / 2;
            if lambda_with(&c.a, &c.q, 2, mi).unwrap().2 {
                haut = mi;
            } else {
                bas = mi + 1;
            }
        }
        eprintln!("{} : {} pas", c.id, bas);
    }
}

/// Le même problème décalé d'un vecteur entier donne les mêmes coûts et des candidats décalés
/// d'autant : la recherche ne dépend pas de l'origine.
#[test]
fn invariance_par_translation_entiere() {
    for c in cas().iter().take(3) {
        let k = DVector::from_fn(c.a.len(), |i, _| ((i as f64) * 37.0 - 200.0).round());
        let (c0, d0, _) = lambda_with(&c.a, &c.q, 2, MAX_SEARCH_ITER).unwrap();
        let (c1, d1, _) = lambda_with(&(&c.a + &k), &c.q, 2, MAX_SEARCH_ITER).unwrap();
        for i in 0..2 {
            assert!(proche(d1[i], d0[i]), "{}", c.id);
            assert_eq!(&c1[i] - &k, c0[i].clone(), "{}", c.id);
        }
    }
}
