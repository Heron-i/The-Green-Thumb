# General Info
For Colorado State University's Operating Systems course, we were tasked with creating a term project that would address a real-world problem and present a solution that isn't easily solved with an application. This project suggests utilizing a low cost, single-board computer (Raspberry Pi) with a minimum of two sensors.

## Our Project: The Plant Owner's Capable Assistant (in-progress)
For our project, we are creating a mini houseplant assistant that enables a user to give their plants the best care possible by measuring soil-moisture and light exposure. We believe this project is not easily solved by an app, and that current similar products on the market, have shown common gaps in their capabilities. Thus, we want to create an effective solution that will help bridge the communication gap between plants and humans.

## Plant notifications
The web dashboard's **Notifications** card tells you what the plant needs right now: water it when the soil is dry or its every-N-days watering is due, hold off when the soil stays too wet, move it to a brighter spot after a day with too little light, and check a sensor's cable when it stops sending. When it notices you watered the plant, it says so for the next 24 hours. **Notification history** keeps the newest 64 of these, including when each problem was over. Nothing to set up: they come with the dashboard below.

## Web dashboard
The Pi also serves a page that shows the plant's soil moisture, light, overall status, current notifications and their history. It refreshes itself every 15 s. It needs no internet and no cloud service: any phone or computer on the same Wi-Fi can open it.

**Your plant:** the first time you open the page it asks about the plant this Pi is watching: its name, how often it needs water (every 1 to 60 days) and how much light it likes (dark, indirect sunlight or full sunlight). The Pi remembers it, even after a restart. The page then shows the plant's name at the top, reminds you when it's time to water, and judges each day's light against that plant's needs. The watering interval also sets when the soil counts as too dry or too wet, so a plant you water every few days is warned sooner than one that likes to dry out (numbers in `notes/Calibration.md`). **Set a new plant** (top right) replaces it.

**Last 7 days:** a row of day letters for the past week (today last). Tap a day to see its light against the plant's target and its soil moisture (driest, wettest, and how much of the day it was too dry or too wet). Days follow the Pi's time zone (`timedatectl` shows it; `sudo timedatectl set-timezone America/Denver` sets it).

**Address:** `http://<hostname>.local:8080`, where `<hostname>` is the Pi's name (run `hostname` on the Pi to see it). For a Pi named `plantpi` that is `http://plantpi.local:8080`. If `.local` names don't work on your network or phone, use the Pi's IP address instead: `hostname -I` prints it, e.g. `http://192.168.1.42:8080`.

To set it up or update it, on the Pi, from `~/The-Green-Thumb`:
1. `git pull`, then `make supervisor` (builds `web_server` and copies the page into `build/web/`)
2. `tools/install-service.sh` (the unit now starts the dashboard with `-W 8080`; the script prints this Pi's dashboard address at the end)
3. `sudo systemctl restart green-thumb`

It starts with the rest of Green Thumb at boot (`sudo systemctl enable green-thumb`), as the last child of the supervisor, which restarts it if it crashes or hangs. It only reads the stored log, so a problem with the page never affects the sensors or storage. Its log lines are in the journal under component `web`: `sudo journalctl -u green-thumb --no-pager -n 40`.

Readings reach the page about a minute after they are taken, because storage writes to the SD card once a minute. Why it doesn't open by itself when you join the Wi-Fi (a "captive portal") is explained in `notes/Web-Dashboard.md`.

