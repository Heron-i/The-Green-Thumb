// Green Thumb dashboard: fetches /api/status every 15 s, /api/plant (the
// plant profile and the 7-day report) every 30 s and /api/history every
// 60 s from web_server, and redraws each card.
//
// Extending the page: each card in index.html is a <section data-card="NAME">,
// and CARDS below maps each name to the API it reads ("status", "plant" or
// "history") and a render(section, data) function. A new card, such as a
// graph, is a new section plus a new entry here (and a new /api/... route
// in src/web/http_req.c if it needs new data). Every value from the server
// is set with textContent, never as HTML.
//
// The plant: until this Pi has one, the "Set up your plant" form opens by
// itself; "Set a new plant" opens it again. Saving posts the form to
// /api/plant, which replaces the old plant.
"use strict";

const STATUS_PERIOD_MS = 15000;
const PLANT_PERIOD_MS = 30000;
const HISTORY_PERIOD_MS = 60000;
const FETCH_TIMEOUT_MS = 8000;
const SAVED_REFRESH_MS = 2000;   // the Pi re-reads its log after a save

// The newest answer from each API, so one card can use another's data.
const latest = { status: null, plant: null, history: null };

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
  water_due: "warn",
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

// The status title, given the plant's name ("Your plant" until one is set).
const STATUS_WORDS = {
  ok: [(name) => name + " is doing well", "Soil moisture and light are in range."],
  needs_water: [(name) => name + " needs water", ""],
  overwatered: [(name) => name + "'s soil is too wet", ""],
  low_light: [(name) => name + " needs more light", ""],
  sensor_problem: [() => "Check a sensor", ""],
  unknown: [() => "Waiting for readings",
            "Nothing is stored yet. The sensors send their first readings within a few minutes."],
};

const LIGHT_WORDS = { dark: "Dark", indirect: "Indirect sunlight", full: "Full sunlight" };

function plantName() {
  const profile = latest.plant && latest.plant.profile;
  return profile ? profile.name : "Your plant";
}

function renderStatus(section, data) {
  const words = STATUS_WORDS[data.plant] || STATUS_WORDS.unknown;
  section.dataset.state = data.plant;
  field(section, "title").textContent = words[0](plantName());
  const first = data.active[0];
  field(section, "detail").textContent = words[1] || (first ? plainText(first.text) : "");
  const profile = latest.plant && latest.plant.profile;
  field(section, "plant").textContent = profile
    ? "Water every " + (profile.water_days === 1 ? "day" : profile.water_days + " days") +
      " · " + (LIGHT_WORDS[profile.light] || profile.light)
    : "";
}

// ---- the 7-day report ----

const VERDICT_WORDS = {
  enough: "Enough light", low: "Too little light", in_progress: "Today, so far",
  not_enough_readings: "Too few light readings to judge", no_data: "No light readings",
};

let selectedDate = null;   // the day the user tapped ("2024-10-04"); null = today

// "2024-10-04" as a local Date (not UTC midnight, which is the day before
// in the Americas).
function dateOf(text) {
  const [year, month, day] = text.split("-").map(Number);
  return new Date(year, month - 1, day);
}

function dayReport(panel, day, data) {
  panel.replaceChildren();
  panel.append(el("h3", "", dateOf(day.date).toLocaleDateString(undefined,
    { weekday: "long", month: "long", day: "numeric" })));
  const verdict = el("p", "verdict", VERDICT_WORDS[day.verdict] || day.verdict);
  verdict.dataset.verdict = day.verdict;
  panel.append(verdict);

  // Each row: a bar (when there is data) with a one-line caption under it.
  const facts = el("dl", "facts");
  const light = el("dd");
  if (day.light) {
    light.append(lightBar(day.light.lux_hours, data.target_lux_hours), el("p", "note",
      Math.round(day.light.lux_hours).toLocaleString() + " of " +
      data.target_lux_hours.toLocaleString() + " lux-hours (" + day.light.covered_pct +
      "% of the day" + (day.verdict === "in_progress" ? " so far" : "") + " measured)"));
  } else {
    light.textContent = "No light readings";
  }
  facts.append(el("dt", "", "Light"), light);
  const soil = el("dd");
  if (day.soil) {
    soil.append(soilRangeGauge(day.soil.min, day.soil.max, data), el("p", "note",
      "Driest " + day.soil.min + ", wettest " + day.soil.max + ". " + day.soil.dry_pct +
      "% of readings too dry, " + day.soil.wet_pct + "% too wet."));
  } else {
    soil.textContent = "No soil readings";
  }
  facts.append(el("dt", "", "Soil"), soil);
  panel.append(facts);
}

function renderWeek(section, data) {
  const strip = field(section, "strip");
  const days = data.report;
  const today = days[days.length - 1];
  if (!days.some((day) => day.date === selectedDate)) selectedDate = today.date;
  strip.replaceChildren();
  for (const day of days) {
    const date = dateOf(day.date);
    const button = el("button", "day");
    button.type = "button";
    button.setAttribute("role", "tab");
    button.setAttribute("aria-selected", String(day.date === selectedDate));
    button.dataset.verdict = day.verdict;
    button.title = date.toLocaleDateString(undefined, { weekday: "long", month: "short", day: "numeric" });
    button.append(el("span", "day-letter", date.toLocaleDateString(undefined, { weekday: "narrow" })),
                  el("span", "day-number", String(date.getDate())),
                  el("span", "day-dot"));
    button.addEventListener("click", () => {
      selectedDate = day.date;
      renderWeek(section, data);
    });
    strip.append(button);
  }
  dayReport(field(section, "report"), days.find((day) => day.date === selectedDate), data);
}

// ---- the plant header and form ----

function renderPlant(data) {
  const profile = data.profile;
  document.getElementById("plant-name").textContent = profile ? profile.name : "Your plant";
  document.title = profile ? profile.name + " · Green Thumb" : "Green Thumb";
  document.getElementById("new-plant").hidden = !profile;
  // No plant yet: the form opens by itself (and can't be cancelled).
  if (!profile && document.getElementById("setup").hidden) openSetup(false);
}

function openSetup(replacing) {
  const form = document.getElementById("setup-form");
  form.reset();
  document.getElementById("setup-title").textContent =
    replacing ? "Set a new plant" : "Set up your plant";
  document.getElementById("setup-intro").textContent = replacing
    ? "This replaces " + plantName() + ". Green Thumb then judges light and watering for the new plant."
    : "Tell Green Thumb about the plant this Pi is watching. It remembers it, even after a restart.";
  document.getElementById("setup-cancel").hidden = !replacing;
  document.getElementById("setup-error").hidden = true;
  document.getElementById("setup").hidden = false;
  form.elements.namedItem("name").focus();
}

function closeSetup() {
  document.getElementById("setup").hidden = true;
}

function showSetupError(text) {
  const error = document.getElementById("setup-error");
  error.textContent = text;
  error.hidden = false;
}

async function savePlant(event) {
  event.preventDefault();
  const form = event.target;
  const name = form.elements.namedItem("name").value.trim();
  const days = Number(form.elements.water_days.value);
  if (name.length === 0) return showSetupError("Please give the plant a name.");
  if (new TextEncoder().encode(name).length > 32) return showSetupError("That name is too long.");
  if (!Number.isInteger(days) || days < 1 || days > 60) {
    return showSetupError("Water every 1 to 60 days.");
  }
  const body = new URLSearchParams({ name: name, water_days: String(days),
                                     light: form.elements.light.value });
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), FETCH_TIMEOUT_MS);
  try {
    const response = await fetch("api/plant", { method: "POST", body: body, signal: controller.signal });
    if (!response.ok) return showSetupError(await response.text());
    closeSetup();
    refreshAll();
    setTimeout(refreshAll, SAVED_REFRESH_MS);   // again once the Pi has re-read its log
  } catch (error) {
    showSetupError("Couldn't reach the plant monitor. Try again.");
  } finally {
    clearTimeout(timer);
  }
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

// Where a lux reading sits on the light gauge (0..100%), on a log scale
// because light spans 1 to ~55,000 lux: dark (below 1,000 lux) takes 0-25%,
// indirect (1,000-10,000) 25-75%, full sun (10,000 up to the sensor's top) 75-100%.
const LUX_INDIRECT = 1000;
const LUX_FULL = 10000;
const LUX_TOP = 54612;   // the BH1750's largest reading (65535 / 1.2)

function luxPercent(lux) {
  let percent;
  if (lux < LUX_INDIRECT) percent = 25 * Math.log10(Math.max(1, lux)) / Math.log10(LUX_INDIRECT);
  else if (lux < LUX_FULL) percent = 25 + 50 * Math.log10(lux / LUX_INDIRECT) / Math.log10(LUX_FULL / LUX_INDIRECT);
  else percent = 75 + 25 * Math.log10(lux / LUX_FULL) / Math.log10(LUX_TOP / LUX_FULL);
  return Math.max(0, Math.min(100, percent));
}

// A bar filling toward the light target, like the Light card's "today" bar.
function lightBar(luxHours, target) {
  const bar = el("div", "progress");
  const fill = el("div", "progress-fill");
  const share = target > 0 ? luxHours / target : 0;
  fill.style.width = Math.min(100, share * 100) + "%";
  fill.classList.toggle("met", share >= 1);
  bar.append(fill);
  return bar;
}

// A soil gauge like the Soil card's, with a band from the driest (low) to
// the wettest (high) raw reading of a day.
function soilRangeGauge(low, high, data) {
  const gauge = el("div", "gauge");
  gauge.append(el("div", "gauge-zone dry"), el("div", "gauge-zone ok"), el("div", "gauge-zone wet"));
  const left = soilPercent(low, data.dry_raw, data.wet_raw);
  const right = soilPercent(high, data.dry_raw, data.wet_raw);
  const band = el("div", "gauge-range");
  band.style.left = left + "%";
  band.style.width = (right - left) + "%";
  gauge.append(band);
  const labels = el("div", "gauge-labels");
  labels.append(el("span", "", "Dry"), el("span", "", "Good"), el("span", "", "Wet"));
  const wrap = el("div");
  wrap.append(gauge, labels);
  return wrap;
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
  const marker = field(section, "marker");
  marker.hidden = light.lux === null;
  if (light.lux !== null) marker.style.left = luxPercent(light.lux) + "%";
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

// The card registry: data-card name -> which API it reads and how it
// draws; `also` names another API whose news redraws it too.
const CARDS = {
  status: { source: "status", also: "plant", render: renderStatus },
  soil: { source: "status", render: renderSoil },
  light: { source: "status", render: renderLight },
  notifications: { source: "status", render: renderNotifications },
  sensors: { source: "status", render: renderSensors },
  week: { source: "plant", render: renderWeek },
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

function drawCards(source) {
  for (const section of document.querySelectorAll("[data-card]")) {
    const card = CARDS[section.dataset.card];
    if (!card || (card.source !== source && card.also !== source)) continue;
    if (latest[card.source] === null) continue;
    try {
      card.render(section, latest[card.source]);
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
    latest[source] = await getJson("api/" + source);
    if (source === "plant") renderPlant(latest.plant);
    drawCards(source);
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

function refreshAll() {
  refresh("plant");
  refresh("status");
  refresh("history");
}

document.getElementById("setup-form").addEventListener("submit", savePlant);
document.getElementById("setup-cancel").addEventListener("click", closeSetup);
document.getElementById("new-plant").addEventListener("click", () => openSetup(true));

every("plant", PLANT_PERIOD_MS);
every("status", STATUS_PERIOD_MS);
every("history", HISTORY_PERIOD_MS);
// A phone that wakes the page up gets fresh data at once.
document.addEventListener("visibilitychange", () => {
  if (!document.hidden) refreshAll();
});
