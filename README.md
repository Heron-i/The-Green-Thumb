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

