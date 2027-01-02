# Second position calculation (PRIDE PPP-AR, optional)

Version française : [second-calcul-pride.md](second-calcul-pride.md).

Another program can check the position of your base. PRIDE PPP-AR comes from Wuhan University. **It is not shipped with the Station**, which works the same way without it.

- It is a check. It never adopts a position, never refuses one and is never required.
- Nothing is sent to its authors. The calculation runs without network access.
- Agreement between the two calculations is not proof: they use the same measurements and the same antenna entry.
- No accuracy is promised. **Not tested on a real Raspberry Pi.**
- In the page, **Settings**: the “Compute the base position” card runs our computation, then PRIDE if it is installed and on (it is on by default). The command described below still works.

## Install

- **New Station installation** (`install.sh`): PRIDE is requested at the end and the Station does not wait for it; a failure stops nothing. Without internet it tries again later. A system image does not contain PRIDE: it installs it on first boot. `--sans-pride` declines it.
- **Existing Station**: run the installer once again, then use the **Install PRIDE** button in the card.
- By hand:

You need a 64-bit system, 500 MB of free memory and 500 MB of free space. A board with 512 MB of memory is not suitable. The `rtkc-pride` file is in the Station package and in `deploy/station/`.

```
sudo bash rtkc-pride installer
```

The command asks for your agreement. It downloads a fixed version from the official repository, checks every file, then builds the program in `/opt/pride-pppar`. Nine files that must not be copied are never downloaded. If anything fails, nothing is installed.

```
sudo rtkc-pride verifier    check the installed files
sudo rtkc-pride retirer     remove the program, its account and its results
```

Remove it before uninstalling the Station. The build tools of your distribution stay in place.

## Calculate

You need at least 2 hours of dual-frequency GPS measurements, a calibrated antenna and the precise files of the CODE centre for that day. Put the files in one folder, with these names:

| Name | Content |
| --- | --- |
| `demande.json` | the request, see the example |
| `mesures.rnx` | measurements, uncompressed RINEX 3 |
| `ephemerides.rnx` | broadcast ephemerides, RINEX 3 |
| `orbites.sp3`, `horloges.clk`, `biais.bia`, `rotation.erp` | CODE products, uncompressed |
| `antennes.atx` | IGS antenna table (`igs20.atx`) |
| `maree.blq` | optional: ocean tide loading of your location, BLQ format |

```json
{"version":1,"id":"test-1","jour":"2026-12-06","final":true,"antenne":"TRM57971.00","radome":"","hauteur_m":2.0431,"gps_utc_s":18,"maree":""}
```

`hauteur_m` goes from the ground marker to the bottom of the antenna. The antenna and height must match the recording. Set `final` to `false` for rapid products.

```
sudo -u rtkc-pride rtkc-station --second-calcul calculer <folder> /var/lib/rtkc-pride/resultat
```

The position of the ground marker (ITRF2020, at the date of the measurements) is in `resultat.json`; `journal.txt` keeps the messages of PRIDE. If it fails, `code` gives the reason.

## Limits

- Without `maree.blq`, ocean tide loading comes from the PRIDE table if one of its points is within 10 km. Otherwise the calculation runs without it and the result says so (`sans_maree`). Near the coast this can cost several millimetres, mostly with a short recording.
- With a receiver that tracks Galileo on E1 and E5b, such as the F9P, only GPS satellites are used (`gps_seul`).
- The calculation stops after 2 hours, or if it needs more than 600 MB of memory.
