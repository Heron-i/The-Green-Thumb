# General Info
For Colorado State University's Operating Systems course, we were tasked with creating a term project that would address a real-world problem and present a solution that isn't easily solved with an application. This project suggests utilizing a low cost, single-board computer (Raspberry Pi) with a minimum of two sensors.

## Our Project: The Plant Owner's Capable Assistant (in-progress)
For our project, we are creating a mini houseplant assistant that enables a user to give their plants the best care possible by measuring soil-moisture and light exposure. We believe this project is not easily solved by an app, and that current similar products on the market, have shown common gaps in their capabilities. Thus, we want to create an effective solution that will help bridge the communication gap between plants and humans.

## Text-message alerts
Green Thumb can text you when the soil is dry or stays too wet, when the plant got too little light, when it notices you watered the plant, when a sensor stops sending, and when each of those is over. It also tells you once things are back to normal, and it never repeats a text, even across restarts.

To turn it on, on the Pi, from `~/The-Green-Thumb`:
1. Make a Twilio account, verify your phone number and get a Twilio number to send from.
2. Put the four settings in `/etc/green-thumb/sms.conf`, owned by root, mode 600:
   ```
   TWILIO_ACCOUNT_SID=AC...
   TWILIO_AUTH_TOKEN=...
   TWILIO_FROM=+1...
   NOTIFY_TO=+1...
   ```
   Never put them in the repo.
3. `make supervisor`, then send a test text: `sudo ./build/plant_notify -t -c /etc/green-thumb/sms.conf`
4. `tools/install-service.sh`, then `sudo systemctl restart green-thumb`

The full steps, what each text says and how the notifier behaves when the network or a sensor fails are in `notes/Sensor-Pipeline.md`, section *SMS notifications and watering detection*.

## Web dashboard
The Pi also serves a page that shows the plant's soil moisture, light, overall status, current notifications and their history. It refreshes itself every 15 s. It needs no internet, no cloud service and no SMS settings: any phone or computer on the same Wi-Fi can open it.

**Your plant:** the first time you open the page it asks about the plant this Pi is watching: its name, how often it needs water (every 1 to 60 days) and how much light it likes (dark, indirect sunlight or full sunlight). The Pi remembers it, even after a restart. The page then shows the plant's name at the top, reminds you when it's time to water, and judges each day's light against that plant's needs. **Set a new plant** (top right) replaces it.

**Last 7 days:** a row of day letters for the past week (today last). Tap a day to see its light against the plant's target and its soil moisture (driest, wettest, and how much of the day it was too dry or too wet). Days follow the Pi's time zone (`timedatectl` shows it; `sudo timedatectl set-timezone America/Denver` sets it).

**Address:** `http://<hostname>.local:8080`, where `<hostname>` is the Pi's name (run `hostname` on the Pi to see it). For a Pi named `plantpi` that is `http://plantpi.local:8080`. If `.local` names don't work on your network or phone, use the Pi's IP address instead: `hostname -I` prints it, e.g. `http://192.168.1.42:8080`.

To set it up or update it, on the Pi, from `~/The-Green-Thumb`:
1. `git pull`, then `make supervisor` (builds `web_server` and copies the page into `build/web/`)
2. `tools/install-service.sh` (the unit now starts the dashboard with `-W 8080`; the script prints this Pi's dashboard address at the end)
3. `sudo systemctl restart green-thumb`

It starts with the rest of Green Thumb at boot (`sudo systemctl enable green-thumb`), as the last child of the supervisor, which restarts it if it crashes or hangs. It only reads the stored log, so a problem with the page never affects the sensors, storage or texts. Its log lines are in the journal under component `web`: `sudo journalctl -u green-thumb --no-pager -n 40`.

Readings reach the page about a minute after they are taken, because storage writes to the SD card once a minute. Why it doesn't open by itself when you join the Wi-Fi (a "captive portal") is explained in `notes/Web-Dashboard.md`.

