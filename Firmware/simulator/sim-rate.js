/* sim-rate.js - the web page simulator: the Teensy's rate control page (RATE_PAGE in zWeb.ino) with a pretend rate controller behind it.
   Part of AiO_WEB, Teensy 4.1 firmware for the AiO v4.5 boards (Firmware/simulator, see README.md there).
   Written 2026 by Claude (Anthropic) for renatorgr.
   The history of changes is in the README changelog and in the git log.
   Licence: GNU General Public License v3 or later (Firmware/v4.5_AiO_WEB/COPYING), WITHOUT ANY WARRANTY.
   SPDX-License-Identifier: GPL-3.0-or-later
*/
// GET and POST /api/rate as zWeb.ino apiRateGet / apiRatePost answer them (the numbers and refusals of RateControl.ino:
// rcApply, rcLastLoop), with made-up values: a tractor at 5 mph (or parked, ?park=1), the pump on when the system is ON,
// the flow following the target, a position going up and down a field for the page's applied map.
// When the firmware's JSON changes (a new field), change it here too: the page is always the newest one from the firmware.
"use strict";
(function () {
const S = window.AioSim, KEY = "aiosim.rate";
const WIDTH_IN = 6 * 30, GPA_MIN = 5, GPA_MAX = 20, MIN_MPH = 0.5, PSI_ALARM = 90;
const parked = S.opt.park === "1", mph = parked ? 0 : 5;
// as the module comes: 10 gal/ac, K 1000, Kp 0.8, Ki 0.4, system OFF; the pins are given to rate control, so the page shows something
const st = Object.assign({gpa: 10, en: 0, pins: 1, k: 1000, kp: 0.8, ki: 0.4}, JSON.parse(sessionStorage.getItem(KEY) || "{}"));
const t0 = Date.now();
let flow = 0, last = Date.now();
const num = v => v === undefined ? NaN : Number(v);
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));

function status() {
 const now = Date.now(), dt = Math.min(1, (now - last) / 1000), t = (now - t0) / 1000;
 last = now;
 const run = !!(st.pins && st.en && mph >= MIN_MPH);
 const tg = run ? st.gpa * mph * WIDTH_IN / 5940 : 0;
 flow = run ? flow + (tg * (1 + 0.02 * Math.sin(t * 1.7)) - flow) * Math.min(1, dt * 1.5) : 0;
 const ap = run ? flow * 5940 / (mph * WIDTH_IN) : 0;
 // up and down a 90 m lane at 5 mph, a lane further east each time
 const lane = Math.floor(t / 40), along = (t % 40) * 2.235, y = lane % 2 ? 90 - along : along;
 return {ok: true, gpa: st.gpa, en: st.en, pins: st.pins, m: run ? 1 : 0, aog: 1, mph: mph, tg: tg, fl: flow, ap: ap,
  ps: st.pins && run ? 42 + 3 * Math.sin(t * 0.9) : 0, du: run ? 28 + 10 * Math.sin(t * 0.5) : 0, k: st.k, kp: st.kp, ki: st.ki,
  fix: 1, lat: 52 + y / 111195, lon: 5 + (lane * 6) / (111195 * Math.cos(52 * Math.PI / 180))};
}

S.hook((method, path, q, body) => {
 if (path !== "/api/rate") return null;
 if (method === "POST") {
  const f = S.form(body), v = {};
  for (const n of ["rate", "en", "k", "kp", "ki", "pins"]) {
   v[n] = f[n] === undefined ? NaN : num(f[n]);
   if (f[n] !== undefined && (f[n].trim() === "" || !isFinite(v[n]))) return S.err(400, "rate control: a number was expected");
  }
  if (!isNaN(v.pins) && v.pins !== 0 && v.pins !== 1) return S.err(400, "rate control: pins must be 0 or 1");
  if (!isNaN(v.pins) && v.pins !== st.pins && !parked) return S.err(409, "autosteer is engaged - disengage it before changing pin assignment");
  if (!isNaN(v.pins)) { st.pins = v.pins; flow = 0; }
  if (!isNaN(v.rate)) st.gpa = clamp(v.rate, GPA_MIN, GPA_MAX);
  if (!isNaN(v.en)) st.en = v.en > 0.5 ? 1 : 0;
  if (!isNaN(v.k) && v.k > 0) st.k = v.k;
  if (!isNaN(v.kp)) st.kp = clamp(v.kp, 0, 10);
  if (!isNaN(v.ki)) st.ki = clamp(v.ki, 0, 10);
  sessionStorage.setItem(KEY, JSON.stringify(st));
 }
 return S.ok(status());
});

// a strip that says it is a simulator, and the page's Status link (the module's own page, "/") to the simulator's Teensy page
const build = () => {
 const b = document.createElement("div");
 b.style.cssText = "padding:7px 16px;background:var(--soft);border-bottom:1px solid var(--line);font-size:13.5px;color:var(--mute)";
 b.id = "simBar";
 b.textContent = "SIMULATOR: made-up values, no module behind this page. " + (parked ? "The tractor is parked." : "The tractor drives at 5 mph with autosteer on.") +
  " ";
 const a = document.createElement("a");
 a.href = "../" + location.search;a.textContent = "Teensy page";a.style.color = "var(--acc)";
 const o = document.createElement("a");
 o.href = location.pathname + (parked ? "" : "?park=1");o.textContent = parked ? "Drive" : "Park the tractor";o.style.cssText = "color:var(--acc);margin-left:12px";
 b.append(a, o);
 document.body.insertBefore(b, document.body.firstChild);
 const home = document.querySelector("nav a[href='/']");
 if (home) home.href = "../" + location.search;
};
if (document.body) build(); else document.addEventListener("DOMContentLoaded", build);
})();
