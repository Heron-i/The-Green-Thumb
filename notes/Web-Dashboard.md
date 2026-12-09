# Web dashboard notes

How the dashboard is put together, and what was found about opening it automatically (captive portal). The setup steps are in `README.md`, section *Web dashboard*.

## How it fits in

- `web_server` (`src/web/web_main.c`) is the supervisor's sixth child (`GT_CHILD_WEB`). It starts last and stops first, and it beats on `sup.sock` like the others. It only runs when `supervisor_main` gets `-W PORT`; the unit passes `-W 8080`.
- It reads `/var/lib/plantpi` read-only through the same log tail plant_notify uses (`include/notify/log_tail.h`). It has no socket to the hub or storage, so it cannot disturb collection, IPC, storage or SMS (Mechanism E).
- The one file it writes is the plant profile, `/var/lib/plantpi-web/plant.conf` (`-P` to the supervisor, `-s` to web_server; systemd creates the folder). A save writes a temporary file, fsyncs it and renames it over the old one, so a power cut leaves the old plant or the new one, never half a file.
- On start it replays the last 7 daily segments, so the history, the light bars and the 7-day report are back after a restart. Then it reads new records every 10 s. Saving a new plant starts the status over with that plant's light target and replays the log the same way.

## The plant profile and the 7-day report

- **One plant per Pi.** The page's form (`POST /api/plant`, a form body of at most 512 B) sets a name (1 to 32 bytes, no control characters), water every 1 to 60 days, and a light choice. `GET /api/plant` returns the profile (null before setup) and the report.
- **Light targets** (lux-hours a day): dark 1500, indirect 6000, full 15000 (`src/web/plant_profile.c`). The page judges each day's light against the chosen plant's target. The SMS low-light check keeps its own fixed threshold: texts don't read the profile.
- **Watering reminder:** "time to water" becomes due N days after the newer of the last watering the sensor detected and the moment the plant was set up. It is never shown while the soil is too wet. It makes the plant status "needs water", behind sensor problems.
- **The report counts the Pi's local days** (TZ, through `localtime_r`), so the letters match the user's week. The analysis engine (and so the light bars and the SMS low-light check) still counts UTC days.
- For each day: lux-hours, the share of the day measured, a verdict (enough, low, too few readings to judge when under 90% was measured, or in progress for today), and the soil's driest and wettest readings with the share of readings below the dry and above the wet threshold.
- Judgements come from the same analysis engine and watering detector as `plant_analyze` and `plant_notify`, with the same wording as the texts (`gt_notify_msg_format`). Because it does not depend on SMS, the page keeps working when texts can't be sent.
- Code split (logic tested on a dev machine, sockets kept thin):

| File | Does | Tests |
|---|---|---|
| `src/web/web_status.c` | newest readings, daily light, event history, 7-day report, watering reminder, snapshot, plant status | `tests/web/test_web_status_*.c` (WSF, WSS, WSE, WSD, WSW) |
| `src/web/plant_profile.c` | the plant profile's checks, form decoding, file format | `tests/web/test_plant_profile.c` (PPF) |
| `src/web/plant_store.c` | saving and loading `plant.conf` | `tests/web/test_plant_store.c` (PLS) |
| `src/web/web_json.c` | `/api/status`, `/api/history` and `/api/plant` JSON | `tests/web/test_web_json.c` (WJS) |
| `src/web/http_req.c` | request parsing, fixed method + path table, POST body, response header | `tests/web/test_http_req.c` (HTP) |
| `src/web/web_server.c` | non-blocking TCP listener, 8 connections, 5 s limit | `tests/web/test_web_server_conn.c` (WSC) |
| `web/index.html`, `web/app.js`, `web/style.css` | the page; one `<section data-card>` per card | checked on the Pi |

**Adding a card** (a graph, say): add a `<section data-card="NAME">` to `web/index.html` and an entry in `CARDS` in `web/app.js`. If it needs new data, add a route to `route_table` in `src/web/http_req.c` and a JSON writer in `src/web/web_json.c`. The JSON carries `"api": 1`, so fields can be added without breaking an older page.

## Opening the page automatically (captive portal)

**Finding: not built. Using a `.local` address, a bookmark and an optional QR code instead.**

A captive portal is the "sign in to Wi-Fi" page a phone pops up when it joins a network. The phone opens a known test URL. The network intercepts every DNS and HTTP request, answers with its own page, and the phone shows that page.

To do this, the Pi would have to **be** the Wi-Fi network (an access point running `hostapd`) and also answer every name lookup (`dnsmasq` pointing everything at itself). That conflicts with how Green Thumb runs:

- **Time:** the Pi has no real-time clock and gets its time from NTP over the home Wi-Fi (DESIGN.md, *Network / time*). As an access point it would be off the home network, so timestamps would drift, and storage would wait for clock sync after each boot.
- **SMS:** texts go through Twilio over the internet. A Pi that is its own network has no internet route, unless it is set up with a second Wi-Fi interface and routing.
- **The user's phone:** while connected to the Pi's network, the phone would lose internet (or keep switching away from it).
- **Both Pis:** each Pi's network settings would have to change, which is risky to do remotely and differs between OS versions (NetworkManager vs. dhcpcd).

A captive portal fits a device being set up for the first time, not one that lives on the home Wi-Fi. If that is ever wanted, it should be a separate setup mode, not the normal running state.

**What we do instead:**
- **`http://<hostname>.local:8080`:** Raspberry Pi OS runs avahi (mDNS), so the name works on iPhones, Macs, Windows 10+, Linux and most recent Android versions with no setup. Where it doesn't, use the IP from `hostname -I`.
- **`tools/install-service.sh`** prints this Pi's own address after installing (from `hostname`, so it is right on both Pis). If `qrencode` is installed (`sudo apt install qrencode`), it also prints a QR code to scan with a phone camera.
- **Bookmark / home-screen shortcut:** on a phone, open the page once and use "Add to Home Screen". It then opens like an app.

## Checks on the Pi

From `~/The-Green-Thumb`, after `make supervisor`, `tools/install-service.sh` and `sudo systemctl restart green-thumb`:
1. Open the printed address on a phone on the same Wi-Fi. The status, soil and light cards fill in within about a minute.
   - The first time, the **Set up your plant** form is open. Save a plant: its name appears at the top, and `cat /var/lib/plantpi-web/plant.conf` shows it. `sudo systemctl restart green-thumb` and reload the page: the plant is still there.
   - **Set a new plant** replaces it; the journal shows `web_plant_saved`.
   - The **Last 7 days** letters end with today in the Pi's time zone (`timedatectl`); tapping a day shows its light and soil.
2. Unplug the soil sensor's cable. Within about 4 minutes (the 180 s soil timeout, plus up to a minute before storage commits the light readings that reveal it), the Sensors card shows soil as **Offline** and the status becomes **Check a sensor**. Plug it back in and it returns to **Online**.
3. `sudo systemctl status green-thumb --no-pager` shows the PIDs. `kill -9` the `web_server` PID. The journal (`sudo journalctl -u green-thumb --no-pager -n 40`) shows `child_exit` and then `child_ready` for `child=web`, and no other child restarts.
4. Stop the service and run the verifier as in CLAUDE.md (`./build/log_verify --sent 0..B /var/lib/plantpi`): 0 lost readings, the same as without the dashboard.
