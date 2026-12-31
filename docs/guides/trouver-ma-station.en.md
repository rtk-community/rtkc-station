<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# Find my Station

*[Version française](trouver-ma-station.md)*

"Find my Station" (« Trouver ma Station ») is a small program for your computer. It looks for the Station on
your local network, shows its address and port, and puts a shortcut on your desktop if you want one.

**Not published yet.** It will come with the Station releases. Until then, you can build it
([technical notes, in French](../../c_port/trouver-station/LISEZMOI.md)).

## 1. Get the right file

| Your computer | File |
| --- | --- |
| Windows 10 or 11 | `trouver-ma-station-windows-x64.exe` (`-arm64` for a PC with an ARM processor) |
| Mac, macOS 11 or later | `trouver-ma-station-macos.zip` |
| Linux | `trouver-ma-station-linux-x64.tar.gz` (`-arm64` for a 64-bit Raspberry Pi) |

## 2. Start it

The program is not signed with Microsoft or Apple, so a warning is normal the first time. Go past it only if
the file comes from the Station's releases page.

- **Windows**: double-click. If "Windows protected your PC" appears, click **More info**, then
  **Run anyway**.
- **Mac**: open the `.zip` file, then "Trouver ma Station". After the first refusal, go to **System Settings ›
  Privacy & Security**, then **Open Anyway**. If the Mac asks for access to the local network, accept:
  nothing can be found without it.
- **Linux**: extract the archive, then right-click `trouver-ma-station` and choose **Run as a Program**.
  Otherwise, type `./trouver-ma-station` in a terminal opened in that folder.

## 3. Choose the Station

A page opens in your browser, in English or French. The search takes about ten seconds.

![A Station found: its name, address, port and two buttons (page in French)](../captures/trouver-ma-station.png)

- **Open** shows the Station's page.
- **Put a shortcut on the desktop** creates "RTKC Station". Nothing is written without this click.

Close the page to stop the program. It never asks for a password. If a Station you do not know appears, do not
give it your password.

## No Station found?

- Has the Station been on for two minutes?
- Is the computer on the same router, and not on a "guest" Wi‑Fi?
- Is a VPN running on the computer? Stop it during the search.
- On a Mac, allow access to the local network, then **Search again**.
- Did you change port 8080? Type yours in the page, then **Search again**.

## What the program does not search

- VPNs, containers and virtual machines are ignored, except a virtual adapter that carries the computer's
  default gateway (Windows and Linux). Bridges and Hyper-V are tried when no other adapter is left.
- Only private addresses are tried (10.x, 172.16 to 172.31, 192.168). A 169.254 address (none received
  from the router), a 100.64 or a public one is not: the page then says that no usable local network
  was found.
- At most 16 Stations are shown.

## The shortcut no longer works?

Your router has probably given the Station another address. Start the program again and choose **Replace the old
one**. To avoid this, reserve the Station's address in the router settings ("static DHCP lease").

## On a phone or tablet

There is no program. In the browser, type the address found by the computer, for example
`http://192.168.1.42:8080`, then choose "Add to Home Screen" in its menu.
