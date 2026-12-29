/* RateControl.ino - 6-row liquid nitrogen rate control for AiO v4.5.
   Written 2026 by Claude (Anthropic) for renatorgr.
   The history of changes is in the README changelog and in the git log.
   Licence: GNU General Public License v3 or later (file COPYING), WITHOUT ANY WARRANTY.
   SPDX-License-Identifier: GPL-3.0-or-later
*/
// Rate valve: PWM pin 2, direction pin 4; pump: pin 3. Flow meter: pin 38; pressure: A10.
// The Rate tab of the web page assigns pins 2-4 to rate control or non-Keya steering; see the README.

#include <EEPROM.h>

const uint8_t RC_PIN_PWM    = 2;               // Cytron PWM1: rate valve PWM
const uint8_t RC_PIN_DIR    = 4;               // Cytron DIR1: rate valve direction
const uint8_t RC_PIN_PUMP   = 3;               // PWM2 net -> LOCK output (Ampseal pin 7): pump on/off
const uint8_t RC_PIN_FLOW   = 38;              // flow meter pulse input (A14, Ampseal 13); pin 36 (SPEED+) is the firmware's speed-pulse output
const uint8_t RC_PIN_PRESS  = A10;             // pin 24: Ampseal pin 10 "Pres/Rem" (pressure sense)

const float RC_WIDTH_IN = 6 * 30.0;
const float RC_GPA_MIN = 5.0, RC_GPA_MAX = 30.0;
const float RC_MIN_MPH = 0.5;
const float RC_PSI_FULL = 100.0;          // 0.5-4.5 V transducer full scale
const float RC_PRESS_DIV = 1.517;         // sensor volts / Teensy volts: the board's 6.2k/12k divider (R6/R55)
const float RC_PSI_ALARM = 90.0;
const uint32_t RC_LOOP_MS = 100;
const int RC_EEPROM_ADDR = 512;           // clear of the v4.5_AiO_WEB records (0-299, note from 1024)
const uint16_t RC_MAGIC = 0x4E52;

struct RcSettings {
  uint16_t magic;
  float gpa;            // target rate, gal/ac
  float pulsesPerGal;   // flow meter K-factor (calibrate!)
  float kp, ki;
  uint8_t enabled;      // UI system enable
  uint8_t ratePins;     // pins 2/3/4 belong to rate control; otherwise rate outputs stay off
} rc = {RC_MAGIC, 10.0, 1000.0, 0.8, 0.4, 0, 0};

volatile uint32_t rcPulses = 0;
float rcFlowGPM = 0, rcTargetGPM = 0, rcPsi = 0, rcDuty = 0, rcInteg = 0;
bool rcPumpOn = false;
uint32_t rcLastLoop = 0, rcLastPulses = 0;
uint32_t rcLastAog = 0;                   // set in the PGN 254 handler

// Calibration: the pump runs by hand for 20 s, the flow meter pulses are counted, the operator enters the gallons caught
const uint32_t RC_CAL_MS = 20000;
const uint32_t RC_CAL_SETTLE_MS = 2000;   // pulses still counted after the pump stops
const float RC_CAL_MPH = 5.0;             // the valve holds the flow of the target rate at this speed
const uint32_t RC_CAL_MIN_PULSES = 10;
const uint8_t RC_CAL_NONE = 0, RC_CAL_RUN = 1, RC_CAL_SETTLE = 2, RC_CAL_DONE = 3;
uint8_t rcCal = RC_CAL_NONE;
uint32_t rcCalStartMs = 0, rcCalStopMs = 0, rcCalFrom = 0, rcCalPulses = 0;
const char *rcCalWhy = "";                // why the run stopped early
bool rateCalMoving();                     // zWeb.ino

// Tank gauge: flow meter pulses since the tank was last filled, saved so the level is kept over a power-off
const int RC_TANK_ADDR = 560;             // after the rate settings (512-535)
const uint16_t RC_TANK_MAGIC = 0x4B54;
const float RC_TANK_MIN = 1, RC_TANK_MAX = 10000;
const uint32_t RC_TANK_SAVE_MS = 30000;   // while the flow meter runs; also 2 s after it stops
struct RcTank {
  uint16_t magic;
  float gal;            // full tank, gallons
  uint32_t used;        // pulses since the last fill
} rcTank = {RC_TANK_MAGIC, 500.0, 0};
uint32_t rcTankSeen = 0, rcTankSaved = 0, rcTankSaveMs = 0, rcTankPulseMs = 0;

void rcSave() { EEPROM.put(RC_EEPROM_ADDR, rc); }

void rcOnPulse() { rcPulses++; }

void rcTankSave() {
  EEPROM.put(RC_TANK_ADDR, rcTank);
  rcTankSaved = rcTank.used;
  rcTankSaveMs = millis();
}

static void rcTankCount() {
  noInterrupts(); uint32_t p = rcPulses; interrupts();
  if (p == rcTankSeen) return;
  rcTank.used += p - rcTankSeen;
  rcTankSeen = p;
  rcTankPulseMs = millis();
}

float rcTankLeft() { return max(rcTank.gal - rcTank.used / rc.pulsesPerGal, 0.0f); }

void rcTankRefill() {
  rcTankCount();
  rcTank.used = 0;
  rcTankSave();
  StatusLog.line("[status] Rate tank reset to full: %.0f gal", rcTank.gal);
}

void rcTankSize(float gal) {
  if (isnan(gal)) return;
  rcTank.gal = constrain(gal, RC_TANK_MIN, RC_TANK_MAX);
  rcTankSave();
}

void rcClose() {
  if (rc.ratePins) {
    analogWrite(RC_PIN_PWM, 0);
    digitalWrite(RC_PIN_PUMP, LOW);
  }
  rcPumpOn = false;
  rcDuty = 0;
  rcInteg = 0;
}

bool rcOwnsPins() { return rc.ratePins; }

void rcCalStart() {
  if (rcCal == RC_CAL_RUN) return;
  noInterrupts(); rcCalFrom = rcPulses; interrupts();
  rcCalStartMs = millis();
  rcCalPulses = 0;
  rcCalWhy = "";
  rcInteg = 0;
  rcCal = RC_CAL_RUN;
  StatusLog.line("[status] Rate calibration run: pump on for %lu s", (unsigned long)(RC_CAL_MS / 1000));
}

void rcCalStop(const char *why) {
  if (rcCal != RC_CAL_RUN) return;
  rcCal = RC_CAL_SETTLE;
  rcCalStopMs = millis();
  rcCalWhy = why;
  rcTargetGPM = 0;
  rcClose();
  if (*why) StatusLog.line("[status] Rate calibration run stopped: %s", why);
}

// Pump and valve off, before anything that stops the main loop (receiver bridge, firmware install)
void rcStop(const char *why) {
  rcCalStop(why);
  rcClose();
  rcTankCount();
  if (rcTank.used != rcTankSaved) rcTankSave();
}

// New Pulses/gal from the pulses of the last calibration run; false = no usable run
bool rcCalApply(float gal) {
  if (rcCal != RC_CAL_DONE || rcCalPulses < RC_CAL_MIN_PULSES || !(gal > 0)) return false;
  rc.pulsesPerGal = rcCalPulses / gal;
  rcSave();
  StatusLog.line("[status] Rate calibration: %lu pulses / %.2f gal = %.1f pulses/gal", (unsigned long)rcCalPulses, gal, rc.pulsesPerGal);
  return true;
}

static void rcRatePinsSetup() {
  pinMode(RC_PIN_PWM, OUTPUT);
  pinMode(RC_PIN_DIR, OUTPUT);
  pinMode(RC_PIN_PUMP, OUTPUT);
  analogWriteFrequency(RC_PIN_PWM, 490);
}

static void rcAssignPins() {
  DIR1_RL_ENABLE = rc.ratePins ? 44 : 4;
  PWM1_LPWM = rc.ratePins ? 42 : 2;
  PWM2_RPWM = rc.ratePins ? 43 : 3;
}

void rcSetPinOwner(bool ratePins) {
  if ((bool)rc.ratePins == ratePins) return;

  rcCalStop("pin assignment changed");
  rcClose();
  steerPinsOff();
  rc.ratePins = ratePins;
  rcAssignPins();
  if (rc.ratePins) rcRatePinsSetup();
  autosteerOutputPinsSetup();
  steerConfigInit();
  steerPinsOff();
  rcClose();
  rcTargetGPM = 0;
  rcFlowGPM = 0;
  StatusLog.line("[status] Pins 2/3/4 assigned to %s", rc.ratePins ? "rate control (non-Keya steering uses pads 42/43/44)" : "non-Keya steering (rate control outputs off)");
}

void rcMarkAog() { rcLastAog = millis(); }   // called from the PGN 254 handler (Autosteer.ino)

float rcApplied() {                       // gal/ac being applied now
  float mph = gpsSpeed * 0.621371f;
  return (mph >= RC_MIN_MPH && rcPumpOn) ? rcFlowGPM * 5940.0f / (mph * RC_WIDTH_IN) : 0;
}

// Status JSON for GET /api/rate (zWeb.ino)
size_t rcStatusJson(char *buf, size_t cap) {
  float mph = gpsSpeed * 0.621371f;
  float applied = rcApplied();
  uint32_t ran = millis() - rcCalStartMs;
  uint32_t left = rcCal == RC_CAL_RUN && ran < RC_CAL_MS ? (RC_CAL_MS - ran + 999) / 1000 : 0;
  noInterrupts(); uint32_t p = rcPulses; interrupts();
  uint32_t calPulses = rcCal == RC_CAL_RUN || rcCal == RC_CAL_SETTLE ? p - rcCalFrom : rcCalPulses;
  return snprintf(buf, cap,
    "{\"ok\":true,\"gpa\":%.1f,\"en\":%d,\"pins\":%d,\"m\":%d,\"aog\":%d,\"mph\":%.2f,\"tg\":%.3f,\"fl\":%.3f,"
    "\"ap\":%.1f,\"ps\":%.1f,\"du\":%.0f,\"k\":%.1f,\"kp\":%.2f,\"ki\":%.2f,"
    "\"cal\":%d,\"cr\":%lu,\"cp\":%lu,\"cw\":\"%s\",\"tank\":%.0f,\"left\":%.1f}",
    rc.gpa, rc.enabled, rc.ratePins, rcPumpOn, (millis() - rcLastAog) < 1000, mph, rcTargetGPM,
    rcFlowGPM, applied, rcPsi, rcDuty, rc.pulsesPerGal, rc.kp, rc.ki,
    rcCal, (unsigned long)left, (unsigned long)calPulses, rcCalWhy, rcTank.gal, rcTankLeft());
}

// The sprayer module's PGN 160 and 161 (source 123), once a second, to the program's UDP 9999 as
// Sprayer_ESP32 sends them. AgOpenWeb (fork with the rate-coloured coverage) reads the actual and target
// rate from PGN 161 and paints the coverage with them. Units: L/ha, bar, L/min.
static void rcPut(uint8_t *b, int &n, uint32_t v, int bytes) { for (int i = 0; i < bytes; i++) b[n++] = v >> (8 * i); }
static void rcPdm(uint8_t *b, int &n, uint16_t ddi, int32_t v) {   // ISOBUS process data, element 0 (the sprayer)
  b[n++] = 0x03; b[n++] = 0;
  rcPut(b, n, ddi, 2);
  rcPut(b, n, (uint32_t)v, 4);
}
static void rcFinish(uint8_t *b, int &n) {
  uint8_t crc = 0;
  for (int i = 2; i < n; i++) crc += b[i];
  b[n++] = crc;
}

void rcSendAog() {
  const float GAL_L = 3.78541f, GPA_LHA = 9.35396f, PSI_BAR = 0.0689476f;
  uint8_t b[64];
  int n = 0;
  float bar = max(rcPsi, 0.0f) * PSI_BAR;
  float lpm = rcFlowGPM * GAL_L;
  uint8_t sections = relay & 0x3F;

  b[n++] = 0x80; b[n++] = 0x81; b[n++] = 123; b[n++] = 0xA0; b[n++] = 10;
  rcPut(b, n, (uint32_t)(bar * 100), 2);
  rcPut(b, n, (uint32_t)(lpm * 100), 2);
  noInterrupts(); uint32_t p = rcPulses; interrupts();
  rcPut(b, n, (uint32_t)(p / rc.pulsesPerGal * GAL_L * 10), 4);
  b[n++] = rcPumpOn; b[n++] = sections;
  rcFinish(b, n);
  progSend(b, n);

  n = 0;
  b[n++] = 0x80; b[n++] = 0x81; b[n++] = 123; b[n++] = 0xA1; b[n++] = 48;
  rcPdm(b, n, 2,     (int32_t)(rcApplied() * GPA_LHA * 10000));     // actual rate
  rcPdm(b, n, 1,     (int32_t)(rc.gpa * GPA_LHA * 10000));          // target rate
  rcPdm(b, n, 37,    (int32_t)(lpm * 1000000.0f / 60.0f));          // actual flow, mm3/s
  rcPdm(b, n, 141,   rcPumpOn);                                     // work state
  rcPdm(b, n, 194,   (int32_t)(bar * 1000000));                     // actual pressure
  rcPdm(b, n, 57344, rcPsi >= RC_PSI_ALARM ? 2 : 0);                // alarms: pressure high
  rcFinish(b, n);
  progSend(b, n);
}

// Settings from POST /api/rate (zWeb.ino); NAN = not given. Saved to EEPROM.
void rcApply(float rate, float en, float k, float kp, float ki, float pins) {
  if (!isnan(pins)) rcSetPinOwner(pins > 0.5f);
  if (!isnan(rate)) rc.gpa = constrain(rate, RC_GPA_MIN, RC_GPA_MAX);
  if (!isnan(en)) {
    rc.enabled = en > 0.5f;
    if (!rc.enabled) rcCalStop("System OFF");
  }
  if (!isnan(k) && k > 0) rc.pulsesPerGal = k;
  if (!isnan(kp)) rc.kp = constrain(kp, 0, 10);
  if (!isnan(ki)) rc.ki = constrain(ki, 0, 10);
  rcSave();
}

void rateSetup() {
  pinMode(RC_PIN_FLOW, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(RC_PIN_FLOW), rcOnPulse, RISING);

  RcSettings s;
  EEPROM.get(RC_EEPROM_ADDR, s);
  if (s.magic == RC_MAGIC && s.gpa >= RC_GPA_MIN && s.gpa <= RC_GPA_MAX &&
      s.pulsesPerGal > 0 && s.ratePins <= 1) rc = s;
  rc.enabled = 0;  // A saved ON state never starts application automatically after a power-up.
  RcTank t;
  EEPROM.get(RC_TANK_ADDR, t);
  if (t.magic == RC_TANK_MAGIC && t.gal >= RC_TANK_MIN && t.gal <= RC_TANK_MAX) rcTank = t;
  rcTankSaved = rcTank.used;
  rcAssignPins();
  if (rc.ratePins) rcRatePinsSetup();
  rcClose();
}

void rateLoop() {
  uint32_t now = millis();
  if (now - rcLastLoop < RC_LOOP_MS) return;
  float dt = (now - rcLastLoop) / 1000.0f;
  rcLastLoop = now;

  rcTankCount();
  if (rcTank.used != rcTankSaved && (millis() - rcTankPulseMs >= 2000 || millis() - rcTankSaveMs >= RC_TANK_SAVE_MS))
    rcTankSave();

  if (rcCal == RC_CAL_SETTLE && now - rcCalStopMs >= RC_CAL_SETTLE_MS) {
    noInterrupts(); rcCalPulses = rcPulses - rcCalFrom; interrupts();
    rcCal = RC_CAL_DONE;
  }

  if (!rc.ratePins) {
    rcTargetGPM = 0;
    rcFlowGPM = 0;
    rcPsi = 0;
    rcClose();
    return;
  }

  noInterrupts();
  uint32_t p = rcPulses;
  interrupts();
  rcFlowGPM = ((p - rcLastPulses) / rc.pulsesPerGal) / (dt / 60.0f);
  rcLastPulses = p;

  float mph = gpsSpeed * 0.621371f;
  static uint32_t lastAog = 0;
  if (now - lastAog >= 1000) { lastAog = now; rcSendAog(); }
  rcPsi = (analogRead(RC_PIN_PRESS) * (3.3f / 1023.0f) * RC_PRESS_DIV - 0.5f) / 4.0f * RC_PSI_FULL;
  bool aogOk = (now - rcLastAog) < 1000;
  bool wanted = relay & 0x3F;              // any of sections 1-6 requests product

  if (rcCal == RC_CAL_RUN) {
    if (rateCalMoving()) rcCalStop("the tractor moved");
    else if (rcPsi >= RC_PSI_ALARM) rcCalStop("pressure too high");
    else if (now - rcCalStartMs >= RC_CAL_MS) rcCalStop("");
  }
  bool calRun = rcCal == RC_CAL_RUN;

  if (!calRun && !(rc.enabled && aogOk && wanted && mph >= RC_MIN_MPH && rcPsi < RC_PSI_ALARM)) {
    rcTargetGPM = 0;
    rcClose();
    return;
  }

  digitalWrite(RC_PIN_PUMP, HIGH);
  rcPumpOn = true;
  rcTargetGPM = rc.gpa * (calRun ? RC_CAL_MPH : mph) * RC_WIDTH_IN / 5940.0f;
  float err = rcTargetGPM - rcFlowGPM;
  rcInteg = constrain(rcInteg + err * dt, -2.0f, 2.0f);
  float out = rc.kp * err + rc.ki * rcInteg;   // valve drive, -1..1
  digitalWrite(RC_PIN_DIR, out >= 0);
  rcDuty = constrain(fabsf(out) * 100.0f, 0.0f, 100.0f);
  analogWrite(RC_PIN_PWM, (int)(rcDuty * 2.55f));
}
