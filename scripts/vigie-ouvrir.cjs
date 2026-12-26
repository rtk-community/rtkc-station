// SPDX-License-Identifier: AGPL-3.0-or-later
// Les essais fonctionnels utilisent aussi les champs des volets secondaires.
// Utiliser leur commande d'ouverture, sans modifier les champs ni les droits.
module.exports = async function ouvrir(page) {
  await page.addInitScript(() => {
    document.addEventListener("vigie:rendu", () => {
      const main = document.querySelector("[data-lang]:not([hidden]) main");
      if (!main) return;
      for (const titre of main.querySelectorAll("details.pli:not([open]) > summary,details.types:not([open]) > summary")) {
        titre.click();
      }
    });
  });
};
