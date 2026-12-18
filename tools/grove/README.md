# Cardinal Grove

Choose **View > Games and stats > Cardinal Grove** in the full player. A Chromium app window hosts the game when available. With other browsers the game opens in a tab. Windows keeps the game window with the player.

For a separate browser session, run `python -B tools/grove/grove.py` from the Cordinal checkout. On Linux use `python3`.
Keep the terminal open while playing. The local companion exits after three minutes without
a poll or when you press Ctrl+C. Start it again to get a new session link.

The browser needs WebGL 2. Click Sound on to hear the birds. Drag to look and scroll to zoom.
The top left clock opens the sky controls. A simulated day takes six minutes. Use local sky
asks the browser for coordinates and uses the computer's clock, the sun's position and the
hemisphere's meteorological season until you pick another time or season or close the tab.
The game keeps coordinates in memory. When you opt in, the browser asks
[Open-Meteo](https://open-meteo.com/) for current model conditions with coordinates rounded
to two decimals every 15 minutes. You can enter coordinates if location is unavailable.
Selecting a manual time or season stops requests. Overriding weather keeps the local sun.
Weather reverts to simulation on a failed refresh and retries after two minutes.
Snow cover uses reported depth and snowfall. Ice is a visual approximation based on temperature.

Choose Nest & play to check hunger, feed the family, play catch or watch the chicks.
Use Human or Cardinal for direct control. The adults go to their nests at night.

| Keys | Action |
| --- | --- |
| WASD | Move |
| F / V | Fly as the male cardinal or walk as a human |
| Space / Shift | Climb or descend as the bird |
| C / N | Change camera or return to the nest |
| X | Toss the ball, then press again as it returns |
| E / B | Offer seeds or bring food to the chicks |
| J / L | Hunt a bug or bathe |
| 1 to 4 / R | Change season or start a weather change |
| T / G | Open sky controls or family panel |
| M / P / H | Sound, pause or hide controls |

## Saved data

The companion reads version 2 of library.cdb from CORDINAL_DATA, or from the regular
Windows or Linux data folder. The local page polls every 15 seconds. Only the saved
points total in hundredths is returned. Changes appear once the player saves them.
Unreadable files, unsupported versions, missing checksums and files over 128 MiB
show as unavailable. The companion never writes the library or spends points.

Tree height starts near 13 m and rises gradually toward 16.24 m. Time, successful care
and listening points each contribute a bounded bonus. The bonus for points follows the
current total. Browser local storage holds progress for the local port, including the
last total. Use one tab per browser profile. Offline copies have separate saves.

## Maintenance

The launcher assembles the page from the files in this directory without a build.
Run `python -B -m unittest discover tools/grove` for the reader and local transport checks.
The player executable and its startup do not depend on the companion.

The embedded browser renderer uses a subset of Three.js r170 under the MIT license
in THREE-LICENSE.txt. The Northern Cardinal song uses filtered excerpts from
[G. McGrane's public domain field recording](https://commons.wikimedia.org/wiki/File:Northern_Cardinal.ogg).
The rain and wind tracks are synthesized. The local sky uses the
[NOAA solar equations](https://gml.noaa.gov/grad/solcalc/solareqns.PDF).
