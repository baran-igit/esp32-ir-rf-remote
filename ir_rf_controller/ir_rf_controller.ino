#include <Arduino.h>

/*
  ESP32 IR + CC1101 RF Controller (Web UI + Slots + Hold + Logs + Universal Power Off)
  ---------------------------------------------------------------
  Board: ESP32 Dev Module
  Pins:
    IR RX  : GPIO14
    IR TX1 : GPIO17
    IR TX2 : GPIO16

    CC1101 (SPI):
      SCK  : GPIO18
      MISO : GPIO19
      MOSI : GPIO23
      CS   : GPIO25
      GDO0 : GPIO26

  WiFi:
    Set your network name and password in secrets.h (see secrets_example.h)
*/

// ===================== CONSTANTS =====================
static const uint8_t   kMaxSlots   = 10;
static const uint16_t kMaxRawLen  = 500;
static const uint16_t kLogLines   = 150;
static const uint32_t SLOT_MAGIC = 0xB00B1E5;

// ===== IR CAPTURE =====
struct IRCapture {
  bool     have = false;
  uint16_t proto = 0;
  uint16_t bits  = 0;
  uint64_t value = 0;
  uint16_t rawlen = 0;
  uint16_t raw[kMaxRawLen];
  uint32_t timestamp = 0;
  String   rawStr;
  bool     fromExternal = true;
};

// ===== IR SLOT =====
struct IRSlot {
  uint32_t magic = SLOT_MAGIC;
  uint16_t proto = 0;
  uint16_t bits  = 0;
  uint64_t value = 0;
  uint16_t khz   = 38;
  uint16_t rawlen = 0;
  char     name[24];
  uint16_t raw[kMaxRawLen];
};

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <IRremoteESP8266.h>
#include <IRrecv.h>
#include <IRsend.h>
#include <IRutils.h>
#include <SPI.h>
#include <RadioLib.h>

// ===================== WIFI =====================
#if __has_include("secrets.h")
  #include "secrets.h"           // your own WiFi name and password
#else
  #include "secrets_example.h"   // placeholders: compiles, but cannot connect to WiFi
#endif

static const char* HOST_NAME = "irremote";   // the page also opens at http://irremote.local

// ===================== PINS =====================
static const uint16_t IR_RX_PIN  = 14;
static const uint16_t IR_TX1_PIN = 17;
static const uint16_t IR_TX2_PIN = 16;

static const uint8_t RF_SCK_PIN  = 18;
static const uint8_t RF_MISO_PIN = 19;
static const uint8_t RF_MOSI_PIN = 23;
static const uint8_t RF_CS_PIN   = 25;
static const uint8_t RF_GDO0_PIN = 26;

// ===================== WEB / STORAGE =====================
WebServer server(80);
Preferences prefs;

// ===================== LOG =====================
String  logBuf[kLogLines];
uint16_t logHead = 0;
uint32_t logSeq  = 1;

// Captured signals list
#define MAX_CAPTURES 30
IRCapture captures[MAX_CAPTURES];
uint8_t captureIndex = 0;
uint32_t lastCaptureId = 0;

// To BLOCK our own transmissions - DEFINITIVE SOLUTION
bool blockAllIRCapture = false;
uint32_t blockUntil = 0;

// Universal Code Structure
struct UnivCode {
  decode_type_t type;
  uint64_t value;
  uint16_t bits;
  const char* info;
};

// --- COMMON TV POWER CODES ---
const UnivCode tvPowerCodes[] = {
  {NEC, 0x20DF10EF, 32, "LG TV"},
  {SAMSUNG, 0xE0E040BF, 32, "Samsung TV"},
  {SONY, 0xA90, 12, "Sony TV 12b"},
  {SONY, 0xA90, 15, "Sony TV 15b"},
  {NEC, 0x40BF12ED, 32, "Toshiba/Anadolu/Vestel"},
  {NEC, 0x02FD48B7, 32, "Toshiba 2"},
  {RC5, 0xC, 12, "Philips TV (RC5)"},
  {RC6, 0x1000C, 20, "Philips TV (RC6)"},
  {PANASONIC, 0x100BCBD, 48, "Panasonic TV"},
  {NEC, 0x61A0F00F, 32, "McIntosh / JVC"},
  {NEC, 0x143226D9, 32, "Hitachi"},
  {NEC, 0x240C00FF, 32, "Sanyo"},
  {NEC, 0xFF00, 16, "NEC Short"},
  {NEC, 0x00FF40BF, 32, "Vestel / Seg / Regal"},
  {NEC, 0x807F18E7, 32, "Grundig / Arçelik / Beko"},
  {NEC, 0x4FAC05F, 32, "Sharp TV"}
};
const uint8_t numTvCodes = sizeof(tvPowerCodes) / sizeof(UnivCode);

// --- COMMON PROJECTOR POWER CODES ---
const UnivCode projPowerCodes[] = {
  {NEC, 0x41B6DD22, 32, "Epson Power Off"},
  {NEC, 0x00FF906F, 32, "BenQ Power Off"},
  {NEC, 0x2020D22D, 32, "ViewSonic Power"},
  {NEC, 0x32CD807F, 32, "Optoma Power"},
  {NEC, 0x2CC3, 16, "Acer Proj"},
  {NEC, 0x8CC332CD, 32, "Acer Proj 2"},
  {SONY, 0x2A0, 12, "Sony Projector"},
  {NEC, 0x4BB234CB, 32, "InFocus"},
  {NEC, 0x10EFE01F, 32, "Hitachi Proj"},
  {NEC, 0x857A10EF, 32, "Casio Proj"},
  {NEC, 0x1FE48B7, 32, "NEC Projector"}
};
const uint8_t numProjCodes = sizeof(projPowerCodes) / sizeof(UnivCode);


static void logLine(const String& s) {
  logBuf[logHead] = s;
  logHead = (logHead + 1) % kLogLines;
  logSeq++;
  Serial.println(s);
}

static String buildLogDelta(uint32_t since, uint32_t &outNewSeq) {
  outNewSeq = logSeq;
  String out;

  if (since == 0) {
    for (uint16_t i = 0; i < kLogLines; i++) {
      uint16_t idx = (logHead + i) % kLogLines;
      if (logBuf[idx].length()) out += logBuf[idx] + "\n";
    }
    return out;
  }

  if (since >= logSeq) return "";
  uint32_t diff = logSeq - since;
  if (diff > kLogLines) diff = kLogLines;

  for (uint32_t i = 0; i < diff; i++) {
    int idx = (logHead - (int)i - 1 + kLogLines) % kLogLines;
    if (logBuf[idx].length()) out = logBuf[idx] + "\n" + out;
  }
  return out;
}

// ===================== HELPERS =====================
static String u64hex(uint64_t v) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%llX", (unsigned long long)v);
  return String(buf);
}

static uint64_t parseHexU64(String s) {
  s.trim(); s.toUpperCase();
  if (s.startsWith("0X")) s = s.substring(2);
  uint64_t v = 0;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c >= '0' && c <= '9') v = (v << 4) | (uint64_t)(c - '0');
    else if (c >= 'A' && c <= 'F') v = (v << 4) | (uint64_t)(c - 'A' + 10);
  }
  return v;
}

static String htmlEscape(const String& in) {
  String o; o.reserve(in.length() + 16);
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else o += c;
  }
  return o;
}

static bool sameRaw(const uint16_t* a, uint16_t alen, const uint16_t* b, uint16_t blen) {
  if (alen != blen) return false;
  for (uint16_t i = 0; i < alen; i++) {
    uint32_t av = a[i];
    uint32_t bv = b[i];
    uint32_t diff = (av > bv) ? (av - bv) : (bv - av);
    uint32_t tol = (uint32_t)(av / 10) + 30;
    if (diff > tol) return false;
  }
  return true;
}

// Convert RAW data to string
static String rawToString(const uint16_t* raw, uint16_t len) {
  String result = "";
  for (uint16_t i = 0; i < len && i < 10; i++) {
    result += String(raw[i]);
    if (i < len - 1 && i < 9) result += ",";
  }
  if (len > 10) result += "...";
  return result;
}

// ===================== IR =====================
IRrecv irrecv(IR_RX_PIN, 1024, 50, true);
decode_results irRes;
IRsend irsend1(IR_TX1_PIN);
IRsend irsend2(IR_TX2_PIN);
IRCapture lastCap;

// ===== LEARN =====
bool learnArmed = false;
uint32_t learnArmedAt = 0;

// ===== IR debounce =====
uint32_t lastCaptureMs = 0;
uint16_t lastCaptureRawLen = 0;
uint16_t lastCaptureRaw[kMaxRawLen];

// Capture signal and add to list - EXTERNAL DEVICES ONLY
static void addToCaptureList(const decode_results &results, uint16_t* rawArr, uint16_t rawLen, bool fromExternal = true) {
  if (!fromExternal) return; // NEVER add our own transmissions!

  if (captureIndex >= MAX_CAPTURES) {
    captureIndex = 0;
  }

  IRCapture &cap = captures[captureIndex];
  cap.have = true;
  cap.proto = (uint16_t)results.decode_type;
  cap.bits = (uint16_t)results.bits;
  cap.value = (uint64_t)results.value;
  cap.rawlen = rawLen;
  cap.timestamp = millis();
  cap.rawStr = rawToString(rawArr, rawLen);
  cap.fromExternal = fromExternal;

  for (uint16_t i = 0; i < rawLen && i < kMaxRawLen; i++) {
    cap.raw[i] = rawArr[i];
  }

  String pn = typeToString(results.decode_type);
  if (pn == "UNKNOWN") pn = "RAW";

  logLine("[CAP#" + String(captureIndex) + "] 📡 " + pn + " - RAW: " + cap.rawStr + " (len=" + String(rawLen) + ")");

  captureIndex++;
  lastCaptureId++;
}

// ===================== SLOT =====================
static String slotKey(uint8_t id) { return String("s") + id; }

static bool loadSlot(uint8_t id, IRSlot &out) {
  if (id >= kMaxSlots) return false;
  size_t got = prefs.getBytes(slotKey(id).c_str(), &out, sizeof(IRSlot));
  if (got != sizeof(IRSlot) || out.magic != SLOT_MAGIC) return false;
  return true;
}

static bool saveSlot(uint8_t id, const IRSlot &in) {
  if (id >= kMaxSlots) return false;
  return prefs.putBytes(slotKey(id).c_str(), &in, sizeof(IRSlot)) == sizeof(IRSlot);
}

static void eraseSlot(uint8_t id) {
  if (id >= kMaxSlots) return;
  prefs.remove(slotKey(id).c_str());
}

static String protoName(uint16_t p) {
  return typeToString((decode_type_t)p);
}

static IRSlot makeSlotFromCapture(const IRCapture& c, uint16_t khz, const String& name) {
  IRSlot s;
  s.magic  = SLOT_MAGIC;
  s.proto  = c.proto;
  s.bits   = c.bits;
  s.value  = c.value;
  s.khz    = khz;
  s.rawlen = c.rawlen;
  memset(s.name, 0, sizeof(s.name));
  name.substring(0, sizeof(s.name)-1).toCharArray(s.name, sizeof(s.name));
  for (uint16_t i = 0; i < s.rawlen && i < kMaxRawLen; i++) s.raw[i] = c.raw[i]; // never read past kMaxRawLen
  return s;
}

static void sendSlotIR(const IRSlot& s, uint16_t txPin) {
  IRsend* sender = (txPin == IR_TX1_PIN) ? &irsend1 : &irsend2;

  // DEFINITIVE BLOCK: Do not CAPTURE our own transmission!
  blockAllIRCapture = true;
  blockUntil = millis() + 1500; // Block capture for 1.5 seconds

  if (s.rawlen > 0) {
    sender->sendRaw(s.raw, s.rawlen, s.khz);
    logLine("[IR] 📤 TX RAW GPIO" + String(txPin) + " len=" + String(s.rawlen) + " @" + String(s.khz) + "kHz");
    return;
  }

  sender->send((decode_type_t)s.proto, s.value, s.bits);
  logLine("[IR] 📤 TX " + protoName(s.proto) + " GPIO" + String(txPin) + " 0x" + u64hex(s.value) + " (" + String(s.bits) + "b) @" + String(s.khz) + "kHz");
}

// ===================== HOLD MODE =====================
bool holdActive = false;
uint32_t holdStartMs = 0;
uint32_t holdDurationMs = 0;
uint8_t  holdSlot = 0;
uint16_t holdTxPin = IR_TX2_PIN;

static void startHold(uint8_t slotId, uint16_t txPin, uint32_t seconds) {
  holdActive = true;
  holdStartMs = millis();
  holdDurationMs = seconds * 1000UL;
  holdSlot = slotId;
  holdTxPin = txPin;
  logLine("[HOLD] START slot=" + String(slotId) + " tx=GPIO" + String(txPin) + " dur=" + String(seconds) + "s");
}

static void stopHold() {
  holdActive = false;
  logLine("[HOLD] STOP");
}

// ===================== RF (CC1101) =====================
CC1101 radio = CC1101(new Module(RF_CS_PIN, RF_GDO0_PIN, RADIOLIB_NC, RADIOLIB_NC));
bool   rfReady = false;
float rfFreqMHz = 433.92;
float rfRSSI = -120.0f;
uint32_t rfPackets = 0;
String lastRF = "";
uint32_t lastRFms = 0;

static void initRF() {
  logLine("[RF] init...");
  SPI.begin(RF_SCK_PIN, RF_MISO_PIN, RF_MOSI_PIN, RF_CS_PIN);
  delay(50);

  int st = radio.begin();
  if (st != RADIOLIB_ERR_NONE) {
    rfReady = false;
    logLine("[RF] begin FAIL: " + String(st));
    return;
  }
  st = radio.setFrequency(rfFreqMHz);
  if (st != RADIOLIB_ERR_NONE) logLine("[RF] setFrequency WARN: " + String(st));

  radio.setBitRate(2.4);
  radio.setOutputPower(10);

  st = radio.startReceive();
  rfReady = (st == RADIOLIB_ERR_NONE);
  logLine(rfReady ? "[RF] READY @" + String(rfFreqMHz, 2) + "MHz" : "[RF] RX FAIL: " + String(st));
}

static void rfSend(const String& msg) {
  if (!rfReady) {
    logLine("[RF] TX blocked (not ready)");
    return;
  }
  radio.standby();
  delay(5);
  String _tmp = msg;
  int st = radio.transmit(_tmp);
  if (st == RADIOLIB_ERR_NONE) logLine("[RF] TX OK: " + msg);
  else logLine("[RF] TX FAIL: " + String(st));
  delay(5);
  radio.startReceive();
}

static void rfPoll() {
  if (!rfReady) return;

  static uint32_t lastRSSI = 0;
  if (millis() - lastRSSI > 2000) {
    lastRSSI = millis();
    rfRSSI = radio.getRSSI();
  }

  if (radio.available()) {
    String s;
    int st = radio.readData(s);
    if (st == RADIOLIB_ERR_NONE) {
      rfPackets++;
      lastRF = s;
      lastRFms = millis();
      rfRSSI = radio.getRSSI();
      logLine("[RF] RX #" + String(rfPackets) + " (" + String(s.length()) + "B, RSSI " + String(rfRSSI, 1) + "dBm): " + s);
    } else {
      logLine("[RF] RX read FAIL: " + String(st));
    }
    radio.startReceive();
  }
}

// ===================== WEB PAGE =====================
static String pageHtml() {
  String ip = WiFi.localIP().toString();

  String slotsHtml;
  for (uint8_t i = 0; i < kMaxSlots; i++) {
    IRSlot s;
    if (loadSlot(i, s)) {
      String nm = (strlen(s.name) ? String(s.name) : String("(unnamed)"));
      slotsHtml += "<div class='slot'>";
      slotsHtml += "<div><b>Slot " + String(i) + ":</b> " + htmlEscape(nm) + " <span class='tag'>" + htmlEscape(protoName(s.proto)) + "</span></div>";
      slotsHtml += "<div class='mono'>0x" + u64hex(s.value) + " • " + String(s.bits) + "bit • " + String(s.khz) + "kHz</div>";
      slotsHtml += "<div class='row'>";
      slotsHtml += "<button class='b' onclick=\"sendSlot(" + String(i) + ", 16)\">TX16</button>";
      slotsHtml += "<button class='b' onclick=\"sendSlot(" + String(i) + ", 17)\">TX17</button>";
      slotsHtml += "<button class='b2' onclick=\"renameSlot(" + String(i) + ")\">Rename</button>";
      slotsHtml += "<button class='b3' onclick=\"holdSlot(" + String(i) + ")\">Hold</button>";
      slotsHtml += "<button class='bd' onclick=\"if(confirm('Delete this slot?'))eraseSlot(" + String(i) + ")\">Delete</button>";
      slotsHtml += "</div></div>";
    }
  }

  String rfStatus = rfReady ? ("✅ " + String(rfFreqMHz, 2) + "MHz • RSSI " + String(rfRSSI, 1) + "dBm") : "❌ Not ready";

  String h = R"rawliteral(
<!doctype html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 IR/RF</title>
<style>
body{background:#111;color:#eee;font-family:Arial;margin:0;padding:12px}
h2{margin:6px 0;color:#4dabf7}
.box{background:#1b1b1b;border:1px solid #2a2a2a;border-radius:10px;padding:12px;margin:10px 0}
.row{display:flex;flex-wrap:wrap;gap:8px;align-items:center}
input,select,button{padding:10px;border-radius:8px;border:1px solid #333;background:#222;color:#eee}
button{cursor:pointer}
.b{background:#1971c2}
.b2{background:#7048e8}
.b3{background:#2b8a3e}
.bd{background:#c92a2a}
.b-univ{background:#d9480f;font-weight:bold;border:1px solid #ff922b}
.mono{font-family:Consolas,monospace;font-size:12px;color:#ffd43b;margin-top:4px}
.slot{background:#151515;border:1px solid #2a2a2a;border-left:4px solid #7048e8;border-radius:10px;padding:10px;margin:8px 0}
.capture{background:#151515;border:1px solid #2a2a2a;border-left:4px solid #2b8a3e;border-radius:10px;padding:10px;margin:8px 0}
.capture.ext{background:#152515;border-left:4px solid #2b8a3e}
.capture-header{display:flex;justify-content:space-between;align-items:center}
.time{font-size:11px;color:#888}
.raw{font-family:Consolas,monospace;font-size:11px;color:#aaa;margin:4px 0;word-break:break-all}
.tag{display:inline-block;margin-left:8px;padding:2px 8px;border-radius:999px;background:#333;font-size:11px;color:#aaa}
.log{background:#000;color:#0f0;border-radius:10px;padding:10px;height:220px;overflow:auto;white-space:pre-wrap;font-family:Consolas,monospace}
.small{font-size:12px;color:#aaa}
.warn{color:#ff6b6b;font-weight:bold}
.refresh-btn{background:#444;padding:6px 12px;font-size:12px}
</style>
<script>
let logSince=0;
let lastCaptureCount=0;

async function loadLog(){
  try{
    const r = await fetch('/log?since='+logSince+'&t='+Date.now());
    const j = await r.json();
    if(j.seq!==undefined) logSince = j.seq;
    if(j.delta){
      const e=document.getElementById('log');
      e.textContent += j.delta;
      if(e.textContent.length>9000) e.textContent = e.textContent.slice(-8000);
      e.scrollTop = e.scrollHeight;
    }
  }catch(e){}
}

async function loadCaptures(){
  try{
    const r = await fetch('/captures');
    const j = await r.json();
    if(j.count !== lastCaptureCount){
      lastCaptureCount = j.count;
      updateCapturesUI(j.captures);
    }
  }catch(e){console.error(e);}
}

function updateCapturesUI(captures){
  const container = document.getElementById('capturesContainer');
  if(!container) return;

  let html = '';
  let count = 0;

  captures.forEach(cap => {
    if(!cap.external) return;

    const proto = cap.proto === 65535 ? 'RAW' : cap.protoName;

    html += `<div class='capture ext'>`;
    html += `<div class='capture-header'>`;
    html += `<b>#${cap.id} ${proto} <span class="tag">📡 EXTERNAL</span></b>`;
    html += `<span class='time'>${cap.age}s ago</span>`;
    html += `</div>`;

    if(proto !== 'RAW'){
      html += `<div class='mono'>0x${cap.hex} (${cap.bits}b)</div>`;
    }

    html += `<div class='raw'>RAW: ${cap.raw}</div>`;

    html += `<div class='row'>`;
    html += `<button class='b2' onclick=\"saveCapture(${cap.id})\">📥 SAVE</button>`;
    html += `<button class='b' onclick=\"sendCapture(${cap.id}, 16)\">▶️ TX16</button>`;
    html += `<button class='b' onclick=\"sendCapture(${cap.id}, 17)\">▶️ TX17</button>`;
    html += `</div>`;
    html += `</div>`;
    count++;
  });

  if(count === 0){
    html = '<div class="small">Waiting for external signal...</div>';
  }

  container.innerHTML = html;
  document.getElementById('captureCount').innerText = count;
}

async function saveCapture(id){
  const slot = prompt('Save to slot (0-9):', '0');
  if(slot === null) return;

  const name = prompt('Name:', 'IR Code');
  if(name === null) return;

  const khz = prompt('kHz (36,38,40,56):', '38');
  if(khz === null) return;

  const r = await fetch('/savecapture?id=' + id + '&slot=' + slot + '&name=' + encodeURIComponent(name) + '&khz=' + khz);
  const result = await r.text();
  alert(result);
  loadCaptures();
}

async function sendCapture(id, tx){
  await fetch('/sendcapture?id=' + id + '&tx=' + tx);
  setTimeout(loadLog, 250);
}

function sendSlot(id, tx){
  fetch('/send?id=' + id + '&tx=' + tx).then(() => setTimeout(loadLog, 250));
}

function renameSlot(id){
  const nm=prompt('New name:');
  if(nm) fetch('/rename?id='+id+'&name='+encodeURIComponent(nm)).then(() => setTimeout(loadLog, 250));
}

function holdSlot(id){
  const sec=prompt('Hold duration (seconds):', '10');
  const tx=prompt('TX pin (16 or 17):', '16');
  if(sec && tx) fetch('/hold/start?id='+id+'&sec='+sec+'&tx='+tx).then(() => setTimeout(loadLog, 250));
}

function eraseSlot(id){
  if(confirm('Delete this slot?')) fetch('/erase?id='+id).then(() => setTimeout(loadLog, 250));
}

function rfSend(){
  const d=document.getElementById('rfData').value;
  if(d) { fetch('/rf/send?d='+encodeURIComponent(d)).then(() => {document.getElementById('rfData').value=''; setTimeout(loadLog, 250);}); }
}

function saveManual(){
  const id=document.getElementById('mSlot').value;
  const nm=document.getElementById('mName').value;
  const proto=document.getElementById('mProto').value;
  const bits=document.getElementById('mBits').value;
  const hex=document.getElementById('mHex').value;
  const khz=document.getElementById('mKhz').value;
  if(!hex){ alert('Enter HEX'); return; }
  fetch('/setmanual?id='+id+
      '&name='+encodeURIComponent(nm)+
      '&proto='+encodeURIComponent(proto)+
      '&bits='+bits+
      '&hex='+encodeURIComponent(hex)+
      '&khz='+khz).then(() => setTimeout(loadLog, 250));
}

function clearCaptures(){
  if(confirm('Delete all captured signals?')){
    fetch('/clearcaptures').then(() => loadCaptures());
  }
}

function runUniversal(type, txPin) {
  fetch('/universal?type=' + type + '&tx=' + txPin).then(() => setTimeout(loadLog, 250));
}

window.addEventListener('load', ()=>{
  loadLog();
  loadCaptures();
  setInterval(loadLog, 1000);
  setInterval(loadCaptures, 2000);
});
</script>
</head>
<body>
<h2>ESP32 IR / RF Control</h2>

<div class="box">
  <div class="row">
    <div><b>IP:</b> %IP%</div>
    <div class="small">RF: %RFSTATUS%</div>
  </div>
</div>

<div class="box" style="border: 1px solid #d9480f;">
  <h3 style="margin:0 0 8px 0; color: #ff922b;">🚀 UNIVERSAL IR BLASTERS (NO REMOTE NEEDED)</h3>
  <div class="row">
    <div>
      <span><b>📺 TV POWER OFF (All Brands):</b></span>
      <button class="b-univ" onclick="runUniversal('tv', 16)">🔥 BLAST GPIO16</button>
      <button class="b-univ" onclick="runUniversal('tv', 17)">🔥 BLAST GPIO17</button>
    </div>
  </div>
  <div class="row" style="margin-top:10px;">
    <div>
      <span><b>📹 PROJ POWER OFF (All Brands):</b></span>
      <button class="b-univ" onclick="runUniversal('proj', 16)">🔥 BLAST GPIO16</button>
      <button class="b-univ" onclick="runUniversal('proj', 17)">🔥 BLAST GPIO17</button>
    </div>
  </div>
  <div class="small" style="margin-top:6px; color:#ffa8a8;">*Capture is paused automatically while sending, so the device does not record its own signal.</div>
</div>

<div class="box">
  <h3 style="margin:0 0 8px 0;">📟 AUTOMATIC IR CAPTURE</h3>
  <div class="row">
    <div class="small"><b>Our own transmissions are NEVER captured!</b></div>
    <button class="refresh-btn" onclick="loadCaptures()">🔄 Refresh</button>
    <button class="bd" onclick="clearCaptures()">🗑️ Clear</button>
  </div>
  <div class="small">Captured external signals: <span id="captureCount">0</span></div>
</div>

<div class="box">
  <h3 style="margin:0 0 8px 0;">🎯 CAPTURED EXTERNAL SIGNALS</h3>
  <div id="capturesContainer">
    <div class="small">Waiting for external signal...</div>
  </div>
</div>

<div class="box">
  <h3 style="margin:0 0 8px 0;">✏️ Save Manual IR Code to Slot</h3>
  <div class="row">
    <select id="mSlot">
      <option value="0">Slot 0</option><option value="1">Slot 1</option><option value="2">Slot 2</option><option value="3">Slot 3</option><option value="4">Slot 4</option>
      <option value="5">Slot 5</option><option value="6">Slot 6</option><option value="7">Slot 7</option><option value="8">Slot 8</option><option value="9">Slot 9</option>
    </select>
    <input id="mName" placeholder="Name" style="min-width:180px">
    <select id="mProto">
      <option value="NEC" selected>NEC</option>
      <option value="SAMSUNG">SAMSUNG</option>
      <option value="SONY">SONY</option>
      <option value="RC5">RC5</option>
      <option value="RC6">RC6</option>
      <option value="PANASONIC">PANASONIC</option>
    </select>
    <select id="mBits">
      <option value="32" selected>32 bit</option>
      <option value="24">24 bit</option>
      <option value="20">20 bit</option>
      <option value="16">16 bit</option>
      <option value="12">12 bit</option>
    </select>
    <input id="mHex" placeholder="HEX" style="min-width:200px">
    <select id="mKhz"><option value="36">36kHz</option><option value="38" selected>38kHz</option><option value="40">40kHz</option></select>
    <button class="b2" onclick="saveManual()">SAVE MANUALLY</button>
  </div>
</div>

<div class="box">
  <h3 style="margin:0 0 8px 0;">📁 SAVED SLOTS</h3>
  %SLOTS%
</div>

<div class="box">
  <h3 style="margin:0 0 8px 0;">📡 RF (CC1101)</h3>
  <div class="row">
    <input id="rfData" placeholder="RF message (text)" style="min-width:220px">
    <button class="b2" onclick="rfSend()">Send RF</button>
  </div>
</div>

<div class="box">
  <h3 style="margin:0 0 8px 0;">📊 SYSTEM LOGS</h3>
  <pre id="log" class="log">System starting...
</pre>
</div>
</body>
</html>
)rawliteral";

  h.replace("%IP%", ip);
  h.replace("%RFSTATUS%", rfStatus);
  h.replace("%SLOTS%", slotsHtml.length() ? slotsHtml : String("<div class='small'>No slots yet.</div>"));
  return h;
}

// ===================== HANDLERS =====================
static void handleRoot() { server.send(200, "text/html", pageHtml()); }

static void handleLog() {
  uint32_t since = server.hasArg("since") ? (uint32_t)server.arg("since").toInt() : 0;
  uint32_t newSeq = 0;
  String delta = buildLogDelta(since, newSeq);

  String json = "{\"seq\":" + String(newSeq) + ",\"delta\":\"";
  for (size_t i = 0; i < delta.length(); i++) {
    char c = delta[i];
    if (c == '\\') json += "\\\\";
    else if (c == '"') json += "\\\"";
    else if (c == '\n') json += "\\n";
    else if (c == '\r') continue;
    else json += c;
  }
  json += "\"}";
  server.send(200, "application/json", json);
}

static void handleCaptures() {
  String json = "{\"count\":" + String(lastCaptureId) + ",\"captures\":[";

  bool first = true;
  for (int i = 0; i < MAX_CAPTURES; i++) {
    int idx = (captureIndex - i - 1 + MAX_CAPTURES) % MAX_CAPTURES;
    if (captures[idx].have && captures[idx].fromExternal) {
      if (!first) json += ",";
      first = false;

      String pn = protoName(captures[idx].proto);
      if (pn == "UNKNOWN") pn = "RAW";

      json += "{";
      json += "\"id\":" + String(idx) + ",";
      json += "\"proto\":" + String(captures[idx].proto) + ",";
      json += "\"protoName\":\"" + pn + "\",";
      json += "\"bits\":" + String(captures[idx].bits) + ",";
      json += "\"hex\":\"" + u64hex(captures[idx].value) + "\",";
      json += "\"raw\":\"" + htmlEscape(captures[idx].rawStr) + "\",";
      json += "\"rawlen\":" + String(captures[idx].rawlen) + ",";
      json += "\"external\":" + String(captures[idx].fromExternal ? "true" : "false") + ",";
      json += "\"age\":" + String((millis() - captures[idx].timestamp) / 1000);
      json += "}";
    }
  }

  json += "]}";
  server.send(200, "application/json", json);
}

static void handleSaveCapture() {
  if (!server.hasArg("id") || !server.hasArg("slot") || !server.hasArg("name")) {
    server.send(400, "text/plain", "Missing parameter");
    return;
  }

  uint8_t capId = (uint8_t)server.arg("id").toInt();
  uint8_t slotId = (uint8_t)server.arg("slot").toInt();
  String name = server.arg("name");
  uint16_t khz = server.hasArg("khz") ? (uint16_t)server.arg("khz").toInt() : 38;

  if (capId >= MAX_CAPTURES || !captures[capId].have) {
    server.send(404, "text/plain", "Signal not found");
    return;
  }

  if (!captures[capId].fromExternal) {
    server.send(400, "text/plain", "This signal cannot be saved");
    return;
  }

  if (slotId >= kMaxSlots) {
    server.send(400, "text/plain", "Invalid slot");
    return;
  }

  IRSlot s = makeSlotFromCapture(captures[capId], khz, name);
  if (saveSlot(slotId, s)) {
    String pn = protoName(s.proto);
    if (pn == "UNKNOWN") pn = "RAW";
    logLine("[SAVE] Slot " + String(slotId) + " -> " + String(s.name) + " (" + pn + ") RAW len=" + String(s.rawlen));
    server.send(200, "text/plain", "✅ Slot " + String(slotId) + " saved: " + String(s.name));
  } else {
    server.send(500, "text/plain", "Save failed");
  }
}

static void handleSendCapture() {
  if (!server.hasArg("id") || !server.hasArg("tx")) {
    server.send(400, "text/plain", "BAD");
    return;
  }

  uint8_t capId = (uint8_t)server.arg("id").toInt();
  uint16_t tx = (uint16_t)server.arg("tx").toInt();
  uint16_t txPin = (tx == 17) ? IR_TX1_PIN : IR_TX2_PIN;

  if (capId >= MAX_CAPTURES || !captures[capId].have) {
    server.send(404, "text/plain", "Signal not found");
    return;
  }

  IRsend* sender = (txPin == IR_TX1_PIN) ? &irsend1 : &irsend2;
  const IRCapture& cap = captures[capId];

  blockAllIRCapture = true;
  blockUntil = millis() + 1000;

  if (cap.rawlen > 0) {
    sender->sendRaw(cap.raw, cap.rawlen, 38);
    logLine("[TX CAP#" + String(capId) + "] RAW GPIO" + String(txPin) + " len=" + String(cap.rawlen));
  } else {
    sender->send((decode_type_t)cap.proto, cap.value, cap.bits);
    logLine("[TX CAP#" + String(capId) + "] " + protoName(cap.proto) + " GPIO" + String(txPin));
  }

  server.send(200, "text/plain", "OK");
}

static void handleClearCaptures() {
  for (int i = 0; i < MAX_CAPTURES; i++) {
    captures[i].have = false;
  }
  captureIndex = 0;
  lastCaptureId = 0;
  logLine("[CAPTURES] All captures cleared");
  server.send(200, "text/plain", "OK");
}

static void handleLearn() {
  learnArmed = true;
  learnArmedAt = millis();
  logLine("[LEARN] ARMED (next IR signal will be captured once)");
  server.send(200, "text/plain", "OK");
}

static void handleSave() {
  if (!lastCap.have) {
    logLine("[SAVE] No capture yet");
    server.send(200, "text/plain", "NO_CAPTURE");
    return;
  }
  if (!server.hasArg("id")) { server.send(400, "text/plain", "BAD"); return; }
  uint8_t id = (uint8_t)server.arg("id").toInt();
  uint16_t khz = server.hasArg("khz") ? (uint16_t)server.arg("khz").toInt() : 38;
  String nm = server.hasArg("name") ? server.arg("name") : String("Code");

  IRSlot s = makeSlotFromCapture(lastCap, khz, nm);
  if (saveSlot(id, s)) {
    logLine("[SAVE] Slot " + String(id) + " -> " + String(s.name) + " " + protoName(s.proto) + " 0x" + u64hex(s.value));
  } else {
    logLine("[SAVE] FAIL slot " + String(id));
  }
  server.send(200, "text/plain", "OK");
}

static void handleRename() {
  if (!server.hasArg("id") || !server.hasArg("name")) { server.send(400, "text/plain", "BAD"); return; }
  uint8_t id = (uint8_t)server.arg("id").toInt();
  IRSlot s;
  if (!loadSlot(id, s)) { server.send(404, "text/plain", "NO"); return; }
  String nm = server.arg("name");
  memset(s.name, 0, sizeof(s.name));
  nm.substring(0, sizeof(s.name)-1).toCharArray(s.name, sizeof(s.name));
  saveSlot(id, s);
  logLine("[RENAME] Slot " + String(id) + " -> " + String(s.name));
  server.send(200, "text/plain", "OK");
}

static void handleErase() {
  if (!server.hasArg("id")) { server.send(400, "text/plain", "BAD"); return; }
  uint8_t id = (uint8_t)server.arg("id").toInt();
  eraseSlot(id);
  logLine("[ERASE] Slot " + String(id));
  server.send(200, "text/plain", "OK");
}

static void handleSend() {
  if (!server.hasArg("id") || !server.hasArg("tx")) { server.send(400, "text/plain", "BAD"); return; }
  uint8_t id = (uint8_t)server.arg("id").toInt();
  uint16_t tx = (uint16_t)server.arg("tx").toInt();
  uint16_t txPin = (tx == 17) ? IR_TX1_PIN : IR_TX2_PIN;

  IRSlot s;
  if (!loadSlot(id, s)) { server.send(404, "text/plain", "NO"); return; }

  sendSlotIR(s, txPin);
  server.send(200, "text/plain", "OK");
}

static uint16_t protoFromName(const String& p) {
  String u = p; u.toUpperCase();
  if (u == "NEC") return (uint16_t)decode_type_t::NEC;
  if (u == "SAMSUNG") return (uint16_t)decode_type_t::SAMSUNG;
  if (u == "SONY") return (uint16_t)decode_type_t::SONY;
  if (u == "RC5") return (uint16_t)decode_type_t::RC5;
  if (u == "RC6") return (uint16_t)decode_type_t::RC6;
  if (u == "PANASONIC") return (uint16_t)decode_type_t::PANASONIC;
  return (uint16_t)decode_type_t::NEC;
}

static void handleSetManual() {
  if (!server.hasArg("id") || !server.hasArg("hex")) { server.send(400, "text/plain", "BAD"); return; }
  uint8_t id = (uint8_t)server.arg("id").toInt();
  uint64_t v = parseHexU64(server.arg("hex"));
  uint16_t khz = server.hasArg("khz") ? (uint16_t)server.arg("khz").toInt() : 38;
  uint16_t bits = server.hasArg("bits") ? (uint16_t)server.arg("bits").toInt() : 32;
  String proto = server.hasArg("proto") ? server.arg("proto") : String("NEC");
  String nm = server.hasArg("name") ? server.arg("name") : String("");

  IRSlot s;
  s.magic = SLOT_MAGIC;
  s.proto = protoFromName(proto);
  s.bits  = bits;
  s.value = v;
  s.khz   = khz;
  s.rawlen = 0;
  memset(s.name, 0, sizeof(s.name));
  if (nm.length() == 0) nm = proto + String(" ") + String(bits) + "b";
  nm.substring(0, sizeof(s.name)-1).toCharArray(s.name, sizeof(s.name));

  if (saveSlot(id, s)) {
    logLine("[SETMANUAL] Slot " + String(id) + " -> " + String(s.name) + " " + protoName(s.proto) + " 0x" + u64hex(v));
    server.send(200, "text/plain", "OK");
  } else {
    logLine("[SETMANUAL] FAIL Slot " + String(id));
    server.send(500, "text/plain", "FAIL");
  }
}

static void handleHoldStart() {
  if (!server.hasArg("id") || !server.hasArg("sec") || !server.hasArg("tx")) { server.send(400, "text/plain", "BAD"); return; }
  uint8_t id = (uint8_t)server.arg("id").toInt();
  uint32_t sec = (uint32_t)server.arg("sec").toInt();
  uint16_t tx = (uint16_t)server.arg("tx").toInt();
  uint16_t txPin = (tx == 17) ? IR_TX1_PIN : IR_TX2_PIN;

  IRSlot s;
  if (!loadSlot(id, s)) { server.send(404, "text/plain", "NO"); return; }

  startHold(id, txPin, sec);
  server.send(200, "text/plain", "OK");
}

static void handleHoldStop() {
  stopHold();
  server.send(200, "text/plain", "OK");
}

static void handleRFSend() {
  if (server.hasArg("d")) rfSend(server.arg("d"));
  server.send(200, "text/plain", "OK");
}

// ===================== UNIVERSAL POWER CODE HANDLER =====================
static void handleUniversal() {
  if (!server.hasArg("type") || !server.hasArg("tx")) {
    server.send(400, "text/plain", "Bad Request");
    return;
  }

  String targetType = server.arg("type");
  uint16_t tx = (uint16_t)server.arg("tx").toInt();
  uint16_t txPin = (tx == 17) ? IR_TX1_PIN : IR_TX2_PIN;
  IRsend* sender = (txPin == IR_TX1_PIN) ? &irsend1 : &irsend2;

  logLine("[UNIV] Starting brute force on GPIO" + String(txPin) + " for: " + targetType);

  blockAllIRCapture = true;

  if (targetType == "tv") {
    blockUntil = millis() + (numTvCodes * 160);
    for (uint8_t i = 0; i < numTvCodes; i++) {
      sender->send(tvPowerCodes[i].type, tvPowerCodes[i].value, tvPowerCodes[i].bits);
      logLine("[UNIV-TV] Sent: " + String(tvPowerCodes[i].info) + " (0x" + u64hex(tvPowerCodes[i].value) + ")");
      delay(120); 
    }
  } else if (targetType == "proj") {
    blockUntil = millis() + (numProjCodes * 160);
    for (uint8_t i = 0; i < numProjCodes; i++) {
      sender->send(projPowerCodes[i].type, projPowerCodes[i].value, projPowerCodes[i].bits);
      logLine("[UNIV-PROJ] Sent: " + String(projPowerCodes[i].info) + " (0x" + u64hex(projPowerCodes[i].value) + ")");
      delay(120);
    }
  }

  logLine("[UNIV] Brute force complete!");
  server.send(200, "text/plain", "Universal blast completed.");
}

static void handleNotFound() {
  server.send(404, "text/plain", "Not found");
}

// ===================== WIFI CONNECTION =====================
static const char* wifiStatusText(wl_status_t st) {
  switch (st) {
    case WL_NO_SSID_AVAIL:   return "network not found (check the name, it must be 2.4 GHz)";
    case WL_CONNECT_FAILED:  return "connection refused (check the password)";
    case WL_CONNECTION_LOST: return "connection lost";
    case WL_DISCONNECTED:    return "not connected (wrong password or weak signal?)";
    default:                 return "waiting";
  }
}

static void printAddress() {
  Serial.println();
  Serial.println("==============================================");
  Serial.println(" CONNECTED TO: " + WiFi.SSID());
  Serial.println(" OPEN IN BROWSER: http://" + WiFi.localIP().toString());
  Serial.println(" OR:              http://" + String(HOST_NAME) + ".local");
  Serial.println(" (the computer/phone must be on the same WiFi)");
  Serial.println("==============================================");
}

// Lists the networks the ESP32 can see, to spot a wrong name or a 5 GHz-only network
static void printNetworks() {
  Serial.println("[WIFI] Networks this ESP32 can see (2.4 GHz only):");
  int n = WiFi.scanNetworks();
  if (n <= 0) Serial.println("  none");
  for (int i = 0; i < n; i++) {
    Serial.println("  " + WiFi.SSID(i) + "  (" + String(WiFi.RSSI(i)) + " dBm)" +
                   (WiFi.SSID(i) == WIFI_SSID ? "  <-- yours" : ""));
  }
  WiFi.scanDelete();
}

// Called from loop(): announces the address, retries if the connection is down
static void wifiTick() {
  static bool wasConnected = false;
  static bool mdnsUp = false;
  static uint32_t lastTry = 0, lastPrint = 0;
  uint32_t now = millis();

  if (WiFi.status() == WL_CONNECTED) {
    if (!wasConnected) {
      wasConnected = true;
      lastPrint = now;
      if (!mdnsUp) {
        mdnsUp = MDNS.begin(HOST_NAME);
        if (mdnsUp) MDNS.addService("http", "tcp", 80);
      }
      logLine("[SYS] WiFi OK: " + WiFi.localIP().toString());
      printAddress();
    } else if (now - lastPrint > 15000) {      // repeat, so it is visible whenever the monitor is opened
      lastPrint = now;
      Serial.println("[WIFI] Open: http://" + WiFi.localIP().toString() + "  (network: " + WiFi.SSID() + ")");
    }
    return;
  }

  if (wasConnected) {
    wasConnected = false;
    lastTry = now;
    logLine("[SYS] WiFi lost, reconnecting...");
  }
  if (now - lastTry > 20000) {
    lastTry = now;
    Serial.println(String("[WIFI] \"") + WIFI_SSID + "\": " + wifiStatusText(WiFi.status()) + ". Trying again...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

// ===================== SETUP / LOOP =====================
void setup() {
  Serial.begin(115200);
  delay(100);

  prefs.begin("irrf", false);

  pinMode(IR_TX1_PIN, OUTPUT);
  pinMode(IR_TX2_PIN, OUTPUT);
  digitalWrite(IR_TX1_PIN, LOW);
  digitalWrite(IR_TX2_PIN, LOW);

  irrecv.enableIRIn();
  irrecv.setUnknownThreshold(12);
  irrecv.setTolerance(25);
  irsend1.begin();
  irsend2.begin();

  randomSeed(analogRead(0));

  WiFi.mode(WIFI_STA);
  Serial.println(String("\n[WIFI] Connecting to \"") + WIFI_SSID + "\"...");
  if (String(WIFI_SSID) == "YOUR_WIFI_NAME") {
    Serial.println("[WIFI] No WiFi set! Create secrets.h and enter your network name and password.");
  }
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint8_t tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 80) {
    delay(250);
    tries++;
  }
  if (WiFi.status() != WL_CONNECTED) {
    logLine(String("[SYS] WiFi FAIL: ") + wifiStatusText(WiFi.status()));
    WiFi.disconnect();
    printNetworks();
    WiFi.begin(WIFI_SSID, WIFI_PASS);          // wifiTick() keeps trying
  }

  initRF();

  // Web server routes
  server.on("/", handleRoot);
  server.on("/log", handleLog);
  server.on("/captures", handleCaptures);
  server.on("/savecapture", handleSaveCapture);
  server.on("/sendcapture", handleSendCapture);
  server.on("/clearcaptures", handleClearCaptures);
  server.on("/learn", handleLearn);
  server.on("/save", handleSave);
  server.on("/rename", handleRename);
  server.on("/erase", handleErase);
  server.on("/send", handleSend);
  server.on("/setmanual", handleSetManual);
  server.on("/hold/start", handleHoldStart);
  server.on("/hold/stop", handleHoldStop);
  server.on("/rf/send", handleRFSend);
  server.on("/universal", handleUniversal); 
  server.onNotFound(handleNotFound);

  server.begin();
  logLine("[WEB] Server started");
  logLine("[SYS] STRICT FILTERING ACTIVE - Our own transmissions are NEVER captured!");
}

void loop() {
  wifiTick();
  server.handleClient();

  rfPoll();

  static uint32_t lastHoldSend = 0;
  if (holdActive) {
    if (millis() - holdStartMs >= holdDurationMs) {
      stopHold();
    } else if (millis() - lastHoldSend >= 200) {
      lastHoldSend = millis();
      IRSlot s;
      if (loadSlot(holdSlot, s)) {
        sendSlotIR(s, holdTxPin);
      } else {
        stopHold();
      }
    }
  }

  if (irrecv.decode(&irRes)) {
    uint16_t* rawArr = resultToRawArray(&irRes);
    uint16_t rawLen = getCorrectedRawLength(&irRes);
    if (rawLen > kMaxRawLen) rawLen = kMaxRawLen;

    bool isDup = false;
    if (millis() - lastCaptureMs < 350 && lastCaptureRawLen > 0) {
      isDup = sameRaw(rawArr, rawLen, lastCaptureRaw, lastCaptureRawLen);
    }

    if (!isDup) {
      lastCaptureMs = millis();
      lastCaptureRawLen = rawLen;
      for (uint16_t i = 0; i < rawLen; i++) lastCaptureRaw[i] = rawArr[i];

      bool fromExternal = true;
      if (blockAllIRCapture && millis() < blockUntil) {
        fromExternal = false;
      }

      if (fromExternal) {
        addToCaptureList(irRes, rawArr, rawLen, fromExternal);
      }

      if (learnArmed && fromExternal) {
        learnArmed = false;
        lastCap.have = true;
        lastCap.proto = (uint16_t)irRes.decode_type;
        lastCap.bits  = (uint16_t)irRes.bits;
        lastCap.value = (uint64_t)irRes.value;
        lastCap.rawlen = rawLen;
        for (uint16_t i = 0; i < rawLen; i++) lastCap.raw[i] = rawArr[i];

        String pn = typeToString(irRes.decode_type);
        logLine("[LEARN] CAPTURED: " + pn + " 0x" + u64hex(lastCap.value) + " (" + String(lastCap.bits) + "b)");
      }
    }

    delete[] rawArr;
    irrecv.resume();
  }

  if (learnArmed && millis() - learnArmedAt > 10000) {
    learnArmed = false;
    logLine("[LEARN] TIMEOUT (no signal)");
  }

  if (blockAllIRCapture && millis() >= blockUntil) {
    blockAllIRCapture = false;
  }

  delay(1);
}