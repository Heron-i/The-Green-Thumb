// Green Thumb dashboard: fetches /api/status every 15 s and /api/history
// every 60 s from web_server, and redraws each card.
//
// Extending the page: each card in index.html is a <section data-card="NAME">,
// and CARDS below maps each name to the API it reads ("status" or
// "history") and a render(section, data) function. A new card, such as a
// weekly report or a graph, is a new section plus a new entry here (and a
// new /api/... route in src/web/http_req.c if it needs new data). Every
// value from the server is set with textContent, never as HTML.
"use strict";

const STATUS_PERIOD_MS = 15000;
const HISTORY_PERIOD_MS = 60000;
const FETCH_TIMEOUT_MS = 8000;

// ---- small helpers ----

function field(section, name) {
  return section.querySelector('[data-field="' + name + '"]');
}

function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

// "Green Thumb: the soil is dry ..." reads oddly on the page itself.
function plainText(text) {
  return text.replace(/^Green Thumb: /, "");
}

function ago(seconds) {
  if (seconds === null || seconds === undefined) return "never";
  if (seconds < 60) return seconds + " s ago";
  if (seconds < 3600) return Math.floor(seconds / 60) + " min ago";
  if (seconds < 172800) return Math.floor(seconds / 3600) + " h ago";
  return Math.floor(seconds / 86400) + " days ago";
}

function when(ms) {
  return new Date(ms).toLocaleString(undefined, {
    weekday: "short", hour: "2-digit", minute: "2-digit", month: "short", day: "numeric",
  });
}

const TONES = {
  soil_dry: "warn", soil_wet: "wet", low_light: "warn", insufficient_data: "warn",
  sensor_offline: "bad", sensor_no_data: "bad", no_data: "bad",
  watered: "ok", soil_dry_cleared: "ok", soil_wet_cleared: "ok", sensor_online: "ok",
  data_resumed: "ok",
};

function eventList(list, events, emptyText) {
  list.replaceChildren();
  if (events.length === 0) {
    list.append(el("li", "empty", emptyText));
    return;
  }
  for (const event of events) {
    const item = el("li");
    item.dataset.tone = TONES[event.kind] || "";
    item.append(el("span", "event-text", plainText(event.text)));
    item.append(el("span", "event-time", when(event.time_ms)));
    list.append(item);
  }
}

// ---- cards ----

const STATUS_WORDS = {
  ok: ["Your plant is doing well", "Soil moisture and light are in range."],
  needs_water: ["Time to water", ""],
  overwatered: ["The soil is too wet", ""],
  low_light: ["Your plant needs more light", ""],
  sensor_problem: ["Check a sensor", ""],
  unknown: ["Waiting for readings",
            "Nothing is stored yet. The sensors send their first readings within a few minutes."],
};

function renderStatus(section, data) {
  const words = STATUS_WORDS[data.plant] || STATUS_WORDS.unknown;
  section.dataset.state = data.plant;
  field(section, "title").textContent = words[0];
  const first = data.active[0];
  field(section, "detail").textContent = words[1] || (first ? plainText(first.text) : "");
}

// Where a raw soil count sits on the gauge (0..100%): the dry, good and wet
// zones take 25%, 50% and 25% of the width.
function soilPercent(raw, dry, wet) {
  const span = wet - dry;
  let percent;
  if (raw < dry) percent = 25 - 25 * Math.min(1, (dry - raw) / (span / 2));
  else if (raw > wet) percent = 75 + 25 * Math.min(1, (raw - wet) / (span / 2));
  else percent = 25 + 50 * (raw - dry) / span;
  return Math.max(0, Math.min(100, percent));
}

function renderSoil(section, data) {
  const soil = data.soil;
  const marker = field(section, "marker");
  if (soil.raw === null) {
    field(section, "value").textContent = "–";
    field(section, "note").textContent = "No soil reading yet.";
    marker.hidden = true;
    return;
  }
  let word = "Good";
  if (soil.raw < soil.dry_raw) word = "Dry";
  else if (soil.raw > soil.wet_raw) word = "Wet";
  field(section, "value").textContent = word + " · " + soil.raw;
  marker.hidden = false;
  marker.style.left = soilPercent(soil.raw, soil.dry_raw, soil.wet_raw) + "%";
  field(section, "note").textContent = "Raw reading (dry below " + soil.dry_raw +
    ", wet above " + soil.wet_raw + "), " + ago(soil.age_s) + ".";
}

function renderLight(section, data) {
  const light = data.light;
  const sun = data.sunlight;
  field(section, "value").textContent =
    light.lux === null ? "–" : Math.round(light.lux).toLocaleString() + " lux";
  field(section, "today").textContent = Math.round(sun.today_lux_hours).toLocaleString() +
    " of " + sun.target_lux_hours.toLocaleString() + " lux-hours today (" +
    sun.today_covered_pct + "% of the day so far measured).";
  const fill = field(section, "progress");
  const share = sun.target_lux_hours > 0 ? sun.today_lux_hours / sun.target_lux_hours : 0;
  fill.style.width = Math.min(100, share * 100) + "%";
  fill.classList.toggle("met", share >= 1);

  const bars = field(section, "bars");
  bars.replaceChildren();
  if (sun.days.length === 0) {
    bars.append(el("p", "empty", "Daily totals appear after the first full day."));
    return;
  }
  const top = Math.max(sun.target_lux_hours, ...sun.days.map((day) => day.lux_hours), 1);
  for (const day of sun.days) {
    const bar = el("div", "bar");
    const height = el("div", "bar-fill");
    height.style.height = Math.max(2, 100 * day.lux_hours / top) + "%";
    height.classList.toggle("low", day.lux_hours < sun.target_lux_hours);
    height.classList.toggle("partial", day.covered_pct < 90);
    const label = new Date(day.date_ms).toLocaleDateString(undefined,
      { weekday: "short", timeZone: "UTC" });
    bar.title = Math.round(day.lux_hours).toLocaleString() + " lux-hours, " +
      day.covered_pct + "% measured";
    bar.append(height, el("span", "bar-label", label));
    bars.append(bar);
  }
}

function renderNotifications(section, data) {
  eventList(field(section, "list"), data.active, "No problems right now.");
}

const SENSOR_WORDS = { online: "Online", stale: "No new data", offline: "Offline", no_data: "No data yet" };

function renderSensors(section, data) {
  const list = field(section, "list");
  list.replaceChildren();
  for (const [name, sensor] of [["Soil", data.soil], ["Light", data.light]]) {
    const detail = el("dd");
    const pill = el("span", "pill", SENSOR_WORDS[sensor.state] || sensor.state);
    pill.dataset.state = sensor.state;
    detail.append(pill, document.createTextNode(
      sensor.last_ms === null ? "never read" : "last reading " + ago(sensor.age_s)));
    list.append(el("dt", "", name), detail);
  }
}

function renderHistory(section, data) {
  eventList(field(section, "list"), data.events, "Nothing has happened yet.");
}

// The card registry: data-card name -> which API it reads and how it draws.
const CARDS = {
  status: { source: "status", render: renderStatus },
  soil: { source: "status", render: renderSoil },
  light: { source: "status", render: renderLight },
  notifications: { source: "status", render: renderNotifications },
  sensors: { source: "status", render: renderSensors },
  history: { source: "history", render: renderHistory },
};

// ---- fetching ----

async function getJson(path) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), FETCH_TIMEOUT_MS);
  try {
    const response = await fetch(path + "?t=" + Date.now(), { signal: controller.signal });
    if (!response.ok) throw new Error(path + ": HTTP " + response.status);
    return await response.json();
  } finally {
    clearTimeout(timer);
  }
}

function drawCards(source, data) {
  for (const section of document.querySelectorAll("[data-card]")) {
    const card = CARDS[section.dataset.card];
    if (!card || card.source !== source) continue;
    try {
      card.render(section, data);
    } catch (error) {
      console.error("card " + section.dataset.card, error);   // one card can't break the rest
    }
  }
}

function setOnline(online) {
  document.getElementById("offline-banner").hidden = online;
}

async function refresh(source) {
  try {
    const data = await getJson("api/" + source);
    drawCards(source, data);
    setOnline(true);
    if (source === "status") {
      document.getElementById("updated").textContent = "Updated " +
        new Date().toLocaleTimeString() + " · refreshes every " + STATUS_PERIOD_MS / 1000 + " s";
    }
  } catch (error) {
    setOnline(false);
  }
}

function every(source, periodMs) {
  refresh(source);
  setInterval(() => refresh(source), periodMs);
}

every("status", STATUS_PERIOD_MS);
every("history", HISTORY_PERIOD_MS);
// A phone that wakes the page up gets fresh data at once.
document.addEventListener("visibilitychange", () => {
  if (!document.hidden) {
    refresh("status");
    refresh("history");
  }
});
