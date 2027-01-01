<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Station de RTK Community (RTK Community Station)

*[Version française (complète)](README.md) — the French README and documentation are the reference.*

Free software for a **GNSS RTK base station**. It runs on a Raspberry Pi, or on any Linux machine
with systemd. It reads the GNSS receiver, sends its corrections (RTCM 3) to one or more NTRIP
casters, and offers a local web page (French or English) to set it up and watch it. It works on
its own or connected to the RTK Community Hub
([`rtk-community/rtkc-hub`](https://github.com/rtk-community/rtkc-hub)).

## One Station, everything included

There is **one program**, `rtkc-station`, with every feature available from the start: up to
**4 receivers** on the same antenna, hourly recording, backup input, cross-checking between
receivers and every caster. A new installation **starts with one receiver**; you add the others
when you plug them in and choose each one's role by hand. There are no separate editions and no
simple or pro mode any more. Installations made with the two former
editions ("Station" and "Station Master") keep all their settings and features.

It also offers local outputs (local NTRIP caster, TCP server, serial port), RINEX and RTCM
recording, takeover of an RTKBase installation with rollback, encrypted backups (off by
default), and signed updates from a hub (off until you allow them). If a new version starts badly
or the base no longer broadcasts as before, the Station goes back to the previous version by itself.

## Receivers

| | State |
| --- | --- |
| Receiver sending **RTCM 3** | supported: the normal case |
| u-blox (UBX) and Septentrio (SBF) raw data, converted by the Station | written, **not yet tried on hardware** |
| **Unicore** proprietary raw format | **not supported**: set the receiver to RTCM 3 |
| Setting up a new receiver from the page (each command shown before it is sent) | written, **not yet tried on hardware** |

**Hardware seen in service**, as an RTCM 3 relay only (no command sent to the receiver):
**Septentrio mosaic-X5**, **Unicore UM980** and **u-blox X20P**. Anything else has **not been
tried on hardware**.

## Project state

**Experimental.** The Station is written in **C23** and checked bit for bit against a frozen
Rust reference version ([`oracle/`](oracle/README.md)) that is used for tests only and never
shipped. **The current release candidate is 1.0.0-rc.2, for testing** (it replaces 1.0.0-rc.1;
[release notes, with an English summary](docs/notes-de-version/1.0.0-rc.2.md)); its packages are
signed. **There is no final release yet.**

## Installation

**Recommended storage.** The Station works with an SD card. Continuous recording and position
calculations write data frequently. To reduce card wear, consider an **SSD on the blue USB 3 port**
or an **NVMe drive** if supported. Ideally, put the system and recordings on that drive.
Alternatively, keep the system on the card and use the drive for recordings and calculation files.
Use the official Raspberry Pi power supply. Keep a backup of your settings on a separate device.

You need Linux with systemd and Internet access. On a minimal Debian or Ubuntu system,
install the tools first.

```sh
sudo apt update
```

```sh
sudo apt install -y curl openssl python3 less
```

Then install the signed release candidate.

```sh
curl -fsSLO https://github.com/rtk-community/rtkc-station/raw/v1.0.0-rc.2/deploy/station/install.sh
```

```sh
less install.sh                                   # read it before running it
```

```sh
sudo bash install.sh --version 1.0.0-rc.2
```

The script downloads the package for your machine and **checks its signature**; there is nothing to
compile. The version number is required until there is a final release. It is also in the script's
address, because each version is installed with its own script. The script also sets up a
firewall, then asks whether your access still works: open a second SSH session, then **answer
`o`** (yes); pressing Enter, or no answer within 2 minutes, removes it. Use `--sans-pare-feu` to
skip the firewall.

Open `http://<machine address>:8080` on the same network. **1.0.0-rc.2**, installed by the
command above, uses a wizard. Its code appears at the end of the installation and in the
journal (`sudo journalctl -u rtkc-station`).

The development version opens Home even without a receiver. Plug in a USB receiver or
restore a settings file. The Station can add the first receiver and record observations.
Recording can be stopped and resumed under **Settings → Recording** without interrupting the corrections.
You choose the position and where to send corrections. Direct access on a trusted local
network is open by default. In System › Machine you can set a password for remote access
and also require it on your local network.

To update, run these commands with the new version number in both places. Your settings are kept.

**Offline installation.** Verify the signature and checksum of the package first.
Follow the [release guide](docs/publication.md). Only use `--binary` with a program extracted
from that verified package. This option does not repeat the verification.

All options are listed by `bash install.sh --help`. See
[`INSTALL.md`](INSTALL.md) (French and English),
[`docs/station/INSTALLATION.md`](docs/station/INSTALLATION.md) (in French).

A ready-to-flash Debian 13 image for Raspberry Pi and Orange Pi Zero 3 is being tested, not published yet:
[`docs/images.md`](docs/images.md) (in French).

## License, contributing, security

- License: **GNU Affero General Public License, version 3 or later** (AGPL-3.0-or-later), see
  [`LICENSE`](LICENSE); third-party components in [`THIRD_PARTY.md`](THIRD_PARTY.md).
- Contributing: report problems in the issues; outside pull requests are open, as drafts, see
  [`CONTRIBUTING.md`](CONTRIBUTING.md). Never put a password, key or token in an
  issue. No warranty and no guaranteed support.
- Security: never report a vulnerability in a public issue, see [`SECURITY.md`](SECURITY.md).
