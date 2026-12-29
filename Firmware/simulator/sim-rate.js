/* sim-rate.js - the web page simulator: the Teensy page's Rate tab (zWebPage.h) with a pretend rate controller behind it, called by sim-teensy.js's route.
   Part of AiO_WEB, Teensy 4.1 firmware for the AiO v4.5 boards (Firmware/simulator, see README.md there).
   Written 2026 by Claude (Anthropic) for renatorgr.
   The history of changes is in the README changelog and in the git log.
   Licence: GNU General Public License v3 or later (Firmware/v4.5_AiO_WEB/COPYING), WITHOUT ANY WARRANTY.
   SPDX-License-Identifier: GPL-3.0-or-later
*/
// S.rateRoute(): GET and POST /api/rate as zWeb.ino apiRateGet / apiRatePost answer them (the numbers and refusals of RateControl.ino:
// rcApply, rcLastLoop), with made-up values: a tractor at 5 mph (or parked, ?park=1), the pump on when the system is ON,
// the flow following the target.
// When the firmware's JSON changes (a new field), change it here too: the page is always the newest one from the firmware.
"use strict";
(function () {
const S = window.AioSim, KEY = "aiosim.rate";
const WIDTH_IN = 6 * 30, GPA_MIN = 5, GPA_MAX = 30, MIN_MPH = 0.5, PSI_ALARM = 90;
const parked = S.opt.park === "1", mph = parked ? 0 : 5;
// as the module comes: 10 gal/ac, K 1000, Kp 0.8, Ki 0.4, system OFF; the pins are given to rate control, so the page shows something
const st = Object.assign({gpa: 10, en: 0, pins: 1, k: 1000, kp: 0.8, ki: 0.4, tank: 500, used: 0}, JSON.parse(sessionStorage.getItem(KEY) || "{}"));
const t0 = Date.now();
let flow = 0, last = Date.now();
// the calibration run: 20 s, 2 s settle, a pretend meter of 900 pulses/gal
const CAL_MS = 20000, SETTLE_MS = 2000, METER = 900;
let cal = 0, calStart = 0, calStop = 0, calWhy = "";
const num = v => v === undefined ? NaN : Number(v);
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
const calPulses = now => cal ? Math.round((Math.min(now, cal > 1 ? calStop : now) - calStart) / 60000 * st.gpa * 5 * WIDTH_IN / 5940 * METER) : 0;
function stopCal(why, at) { if (cal === 1) { cal = 2; calStop = at; calWhy = why; } }

function status() {
 const now = Date.now(), dt = Math.min(1, (now - last) / 1000), t = (now - t0) / 1000;
 last = now;
 if (cal === 1 && now - calStart >= CAL_MS) stopCal("", calStart + CAL_MS);
 if (cal === 2 && now - calStop >= SETTLE_MS) cal = 3;
 const run = !!(st.pins && (cal === 1 || (st.en && mph >= MIN_MPH)));
 const tg = run ? st.gpa * (cal === 1 ? 5 : mph) * WIDTH_IN / 5940 : 0;
 flow = run ? flow + (tg * (1 + 0.02 * Math.sin(t * 1.7)) - flow) * Math.min(1, dt * 1.5) : 0;
 if (flow) { st.used += flow * dt / 60 * METER; sessionStorage.setItem(KEY, JSON.stringify(st)); }
 const ap = run && mph >= MIN_MPH ? flow * 5940 / (mph * WIDTH_IN) : 0;
 return {ok: true, gpa: st.gpa, en: st.en, pins: st.pins, m: run ? 1 : 0, aog: 1, mph: mph, tg: tg, fl: flow, ap: ap,
  ps: st.pins && run ? 42 + 3 * Math.sin(t * 0.9) : 0, du: run ? 28 + 10 * Math.sin(t * 0.5) : 0, k: st.k, kp: st.kp, ki: st.ki,
  cal: cal, cr: cal === 1 ? Math.ceil((CAL_MS - (now - calStart)) / 1000) : 0, cp: calPulses(now), cw: calWhy,
  tank: st.tank, left: Math.max(0, st.tank - st.used / st.k)};
}

S.rateRoute = (method, path, q, body) => {
 if (path !== "/api/rate") return null;
 if (method === "POST") {
  const f = S.form(body), v = {};
  for (const n of ["rate", "en", "k", "kp", "ki", "pins", "calrun", "calgal", "tank", "refill"]) {
   v[n] = f[n] === undefined ? NaN : num(f[n]);
   if (f[n] !== undefined && (f[n].trim() === "" || !isFinite(v[n]))) return S.err(400, "rate control: a number was expected");
  }
  if (!isNaN(v.pins) && v.pins !== 0 && v.pins !== 1) return S.err(400, "rate control: pins must be 0 or 1");
  if (!isNaN(v.pins) && v.pins !== st.pins && !parked) return S.err(409, "autosteer is engaged - disengage it before changing pin assignment");
  if (!isNaN(v.tank) && !(v.tank >= 1 && v.tank <= 10000)) return S.err(400, "rate control: tank size must be 1 to 10000 gal");
  if (v.calrun === 1 && cal !== 1) {
   if (!st.pins) return S.err(409, "assign pins 2/3/4 to rate control first");
   if (!parked) return S.err(409, "the tractor is moving or its speed is unknown - stop and wait for a fresh zero-speed reading before calibrating");
  }
  status();
  if (!isNaN(v.pins)) { if (v.pins !== st.pins) stopCal("pin assignment changed", Date.now()); st.pins = v.pins; flow = 0; }
  if (!isNaN(v.rate)) st.gpa = clamp(v.rate, GPA_MIN, GPA_MAX);
  if (!isNaN(v.en)) { st.en = v.en > 0.5 ? 1 : 0; if (!st.en) stopCal("System OFF", Date.now()); }
  if (!isNaN(v.k) && v.k > 0) st.k = v.k;
  if (!isNaN(v.kp)) st.kp = clamp(v.kp, 0, 10);
  if (!isNaN(v.ki)) st.ki = clamp(v.ki, 0, 10);
  if (!isNaN(v.tank)) st.tank = v.tank;
  if (v.refill === 1) st.used = 0;
  if (v.calrun === 1 && cal !== 1) { cal = 1; calStart = Date.now(); calWhy = ""; }
  else if (v.calrun === 0) stopCal("Stop pressed", Date.now());
  if (!isNaN(v.calgal)) {
   const p = calPulses(Date.now());
   if (cal !== 3 || p < 10 || !(v.calgal > 0)) return S.err(409, "no usable calibration run - run the pump, check the flow meter counts pulses, then enter the gallons caught");
   st.k = p / v.calgal;
  }
  sessionStorage.setItem(KEY, JSON.stringify(st));
 }
 return S.ok(status());
};
})();
