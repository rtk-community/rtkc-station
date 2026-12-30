// SPDX-License-Identifier: AGPL-3.0-or-later
// Premier lancement et relances du serveur d’essai, sans accès aux périphériques du poste.
module.exports = function environnement(dossier) {
  const fs = require('node:fs'), path = require('node:path');
  // Une machine d’essai sans service de temps ne doit pas changer le résultat.
  // Le navigateur d’essai, sur 127.0.0.1, tient lieu d’un appareil du réseau local.
  const env = { ST_HORLOGE_ETAT: 'synchro', STATION_LOCAL_NETWORKS: '127.0.0.0/8', ...process.env };
  for (const [cle, nom] of Object.entries({
    STATION_DEV_DIR: 'dev', STATION_SYS_DIR: 'sys',
    STATION_SERIAL_BY_ID: 'dev/serial/by-id', STATION_SERIAL_BY_PATH: 'dev/serial/by-path'
  })) {
    env[cle] = path.resolve(dossier, nom);
    fs.mkdirSync(env[cle], { recursive: true });
  }
  return env;
};
