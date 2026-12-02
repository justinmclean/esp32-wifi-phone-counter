// Wi-Fi phone counter on the M5Stack CoreS3 / CoreS3 SE: roughly how many phones are nearby,
// from the probe requests they send while looking for Wi-Fi. It only listens: it joins no
// network and sends nothing.
//
// A phone looking for Wi-Fi broadcasts probe requests ("is anyone there?", "is network X
// here?"), unencrypted, with its address in them. The CoreS3 listens to everything on
// channels 1, 6 and 11 in turn and picks those out.
//   - Phones now search with random addresses that change often, so one phone shows up
//     under many. They are grouped by what the phone says it supports (the rest of the
//     probe request, which stays the same when the address changes), and only these are
//     counted as phones. Phones of the same model look alike, so this can undercount them.
//   - Fixed addresses are laptops, TVs, gadgets and older phones: shown as other devices,
//     with who made them (the first half of the address, looked up in makers.h) and, if
//     the device says, its model (from the WPS part of the probe request).
// So the count is "about": it misses phones that are quiet (screen off, already connected)
// and hears through walls. "Near" counts strong signals only, roughly this room.
//
// Privacy: addresses and fingerprints are scrambled with a random number picked at each
// start, kept only in memory, and forgotten after 15 minutes. Network names phones ask for,
// and the device names some devices send, are never read. Only counts, makers and models
// are shown or printed.
//
// Serial: "log" prints the counts every 10 s; "list" prints the other devices; "shot"
// saves the screen; "tap X Y" touches it.
#include <M5Unified.h>
#include <WiFi.h>
#include "esp_wifi.h"
#include "esp_random.h"
#include "makers.h"

static const uint8_t CHANNELS[] = {1, 6, 11};
static const uint32_t HOP_MS = 200;
static const uint32_t WINDOW_S[] = {60, 300, 900};
static const char *WINDOW_NAME[] = {"1 min", "5 min", "15 min"};
static const int NEAR_DBM = -65;                // stronger than this: roughly the same room

// ---- listening ---------------------------------------------------------------------------
struct Probe {
  uint32_t addr, fp, oui;                       // oui: the maker part, fixed addresses only
  int8_t rssi;
  bool random;
  uint8_t category;                             // WPS device type, 0 if not sent
  char model[28];                               // WPS maker and model, "" if not sent
};
static QueueHandle_t probes;
static uint32_t salt;                           // random at each start: hashes mean nothing later

// Text from a WPS attribute added to out: printable characters only, runs of spaces as one,
// none at the ends. Some devices send only spaces: then nothing is added.
static void addText(char *out, int size, const uint8_t *p, int n) {
  int o = strlen(out);
  bool space = o > 0;
  for (int i = 0; i < n && o < size - 1; i++) {
    if (p[i] <= 32 || p[i] >= 127) { space = o > 0; continue; }
    if (space && o < size - 2) out[o++] = ' ';
    space = false;
    out[o++] = p[i];
  }
  out[o] = 0;
}

// WPS (Wi-Fi Protected Setup) element: printers, TVs and set-top boxes often include one,
// saying who made them and what they are. Only the maker, model and type are read: the
// device name (attribute 0x1011) can be a person's, and is skipped.
static void readWps(Probe &p, const uint8_t *e, int n) {
  for (int i = 4; i + 4 <= n;) {
    int type = e[i] << 8 | e[i + 1], len = e[i + 2] << 8 | e[i + 3];
    const uint8_t *v = e + i + 4;
    if (i + 4 + len > n) break;
    if (type == 0x1021 || type == 0x1023 || type == 0x1024) addText(p.model, sizeof p.model, v, len);
    if (type == 0x1054 && len >= 2) p.category = v[1];
    i += 4 + len;
  }
}

static uint32_t fnv(uint32_t h, const uint8_t *p, int n) {
  for (int i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
  return h;
}

static void onFrame(void *buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  auto *pkt = (wifi_promiscuous_pkt_t *)buf;
  const uint8_t *f = pkt->payload;
  int len = pkt->rx_ctrl.sig_len - 4;           // without the checksum
  if (len < 24 || f[0] != 0x40) return;         // probe requests only
  const uint8_t *src = f + 10;
  if (src[0] & 1) return;                       // not a real sender
  Probe p = {};
  p.random = src[0] & 2;
  if (!p.random) p.oui = src[0] << 16 | src[1] << 8 | src[2];                        // "locally administered": a made-up address
  p.addr = fnv(2166136261u ^ salt, src, 6);
  // The fingerprint: every element after the header, except the network name asked for (0)
  // and the channel (3), which change from one probe to the next. The name is skipped, never
  // read.
  uint32_t h = 2166136261u ^ salt;
  for (int i = 24; i + 2 <= len;) {
    int id = f[i], n = f[i + 1];
    if (i + 2 + n > len) break;
    if (id != 0 && id != 3) h = fnv(h, f + i, 2 + n);
    const uint8_t *e = f + i + 2;
    if (id == 221 && n >= 4 && e[0] == 0x00 && e[1] == 0x50 && e[2] == 0xF2 && e[3] == 4) readWps(p, e, n);
    i += 2 + n;
  }
  p.fp = h;
  p.rssi = pkt->rx_ctrl.rssi;
  xQueueSend(probes, &p, 0);
}

// ---- what has been heard -----------------------------------------------------------------
// devices: one per fixed address, one per group of random addresses.
// randomAddrs: every random address, and the group it is in.
// prints: every fingerprint of a random address, and the group it is in.
// A phone's probe requests don't all look alike (scans differ), so a group is linked both
// ways: a new address with a known fingerprint joins its group, and a known address with a
// new fingerprint brings that fingerprint into its group.
struct Seen {
  uint32_t key, last;
  int8_t rssi;
  bool random;
  uint32_t group;
  int8_t maker;                                 // devices only: index in MAKER_NAME, -1 unknown
  uint32_t oui;                                 // devices only: the maker part of the address
  uint8_t category;
  char model[28];
};
enum { MAXSEEN = 600 };
struct Table { Seen e[MAXSEEN]; int n; };
static Table devices, randomAddrs, prints;

static Seen *find(Table &t, uint32_t key) {
  for (int i = 0; i < t.n; i++)
    if (t.e[i].key == key) return &t.e[i];
  return nullptr;
}

static Seen &note(Table &t, uint32_t key, bool random, int8_t rssi, uint32_t now) {
  int oldest = 0;
  for (int i = 0; i < t.n; i++) {
    if (t.e[i].key == key && t.e[i].random == random) {
      Seen &s = t.e[i];
      s.rssi = now - s.last > WINDOW_S[2] * 1000 ? rssi : (3 * s.rssi + rssi) / 4;
      s.last = now;
      return s;
    }
    if (t.e[i].last < t.e[oldest].last) oldest = i;
  }
  int i = t.n < MAXSEEN ? t.n++ : oldest;       // full: the one heard longest ago goes
  t.e[i] = {key, now, rssi, random, key, -1, 0, 0, ""};
  return t.e[i];
}

struct Counts { int devices, fixed, groups, randomAddrs; };
static Counts count(uint32_t windowS, bool nearOnly, uint32_t now) {
  Counts c = {};
  for (int i = 0; i < devices.n; i++) {
    const Seen &s = devices.e[i];
    if (now - s.last > windowS * 1000 || (nearOnly && s.rssi < NEAR_DBM)) continue;
    c.devices++;
    if (s.random) c.groups++; else c.fixed++;
  }
  for (int i = 0; i < randomAddrs.n; i++) {
    const Seen &s = randomAddrs.e[i];
    if (now - s.last <= windowS * 1000 && (!nearOnly || s.rssi >= NEAR_DBM)) c.randomAddrs++;
  }
  return c;
}

static int makerOf(uint32_t oui) {
  int lo = 0, hi = NOUIS - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint32_t o = OUIS[mid] >> 8;
    if (o == oui) return OUIS[mid] & 0xFF;
    if (o < oui) lo = mid + 1; else hi = mid - 1;
  }
  return -1;
}

static const char *CATEGORY[] = {"", "computer", "input", "printer", "camera", "storage", "network",
                                 "display", "media player", "games", "phone", "audio", "dock"};

// What an other device is: its model if it says, else its maker and type, else "unknown".
static void describe(const Seen &s, char *out, int size) {
  const char *cat = s.category < 13 ? CATEGORY[s.category] : "";
  if (s.model[0]) snprintf(out, size, "%s", s.model);
  else if (s.maker >= 0) snprintf(out, size, "%s%s%s", MAKER_NAME[s.maker], *cat ? " " : "", cat);
  else snprintf(out, size, "%s", *cat ? cat : "unknown");
}

// The other devices as "Apple 2, HP printer 1, unknown 3", commonest first.
static void otherSummary(uint32_t windowS, bool nearOnly, uint32_t now, char *out, int size) {
  enum { MAXK = 24 };
  char names[MAXK][32];
  int counts[MAXK], k = 0, unknown = 0;
  for (int i = 0; i < devices.n; i++) {
    const Seen &s = devices.e[i];
    if (s.random || now - s.last > windowS * 1000 || (nearOnly && s.rssi < NEAR_DBM)) continue;
    char d[32];
    describe(s, d, sizeof d);
    if (!strcmp(d, "unknown")) { unknown++; continue; }
    int j = 0;
    while (j < k && strcmp(names[j], d)) j++;
    if (j == k) {
      if (k == MAXK) { unknown++; continue; }
      strcpy(names[k], d);
      counts[k++] = 0;
    }
    counts[j]++;
  }
  out[0] = 0;
  for (int done = 0; done < k; done++) {       // commonest first
    int b = -1;
    for (int j = 0; j < k; j++)
      if (counts[j] > 0 && (b < 0 || counts[j] > counts[b])) b = j;
    int o = strlen(out);
    snprintf(out + o, size - o, "%s%s %d", o ? ", " : "", names[b], counts[b]);
    counts[b] = 0;
  }
  if (unknown) {
    int o = strlen(out);
    snprintf(out + o, size - o, "%sunknown %d", o ? ", " : "", unknown);
  }
}

// Probe requests in each 10 s, for the last 5 minutes.
enum { BARS = 30, BAR_MS = 10000 };
static int bars[BARS], barNow;

static void forget(Table &t, uint32_t now) {    // past the longest window: gone
  int j = 0;
  for (int i = 0; i < t.n; i++)
    if (now - t.e[i].last <= WINDOW_S[2] * 1000) t.e[j++] = t.e[i];
  t.n = j;
}

// ---- screen ------------------------------------------------------------------------------
static int W, H;
static const int TOP_H = 44, AREA_Y = 48, AREA_H = 218, BTN_Y = 272, BTN_H = 42;
static M5Canvas canvas(&M5.Display);
static int windowI = 1;                         // 5 min

static void drawTop(const char *l1, const char *l2) {
  M5.Display.fillRect(0, 0, W, TOP_H, TFT_NAVY);
  M5.Display.setTextColor(TFT_WHITE, TFT_NAVY);
  M5.Display.setTextDatum(top_left);
  M5.Display.setFont(&fonts::FreeSansBold9pt7b);
  M5.Display.drawString(l1, 8, 4);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.drawString(l2, 8, 25);
}

static void drawButton(int x, int w, const char *label, uint16_t bg) {
  M5.Display.fillRoundRect(x, BTN_Y, w, BTN_H, 8, bg);
  M5.Display.setTextColor(TFT_WHITE, bg);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setFont(&fonts::FreeSansBold9pt7b);
  M5.Display.drawString(label, x + w / 2, BTN_Y + BTN_H / 2);
}

static void drawButtons() {
  char s[16];
  snprintf(s, sizeof s, "Last %s", WINDOW_NAME[windowI]);
  drawButton(6, W - 12, s, TFT_DARKCYAN);
}

static void drawArea(uint32_t now) {
  Counts c = count(WINDOW_S[windowI], false, now), cn = count(WINDOW_S[windowI], true, now);
  char s[64];
  canvas.fillSprite(TFT_BLACK);
  canvas.setTextDatum(middle_center);
  // Phones near (roughly this room) and in range (through walls too), side by side.
  canvas.setFont(&fonts::FreeSansBold24pt7b);
  canvas.setTextColor(TFT_GREEN);
  snprintf(s, sizeof s, "%d", cn.groups);
  canvas.drawString(s, W / 4, 24);
  canvas.setTextColor(TFT_WHITE);
  snprintf(s, sizeof s, "%d", c.groups);
  canvas.drawString(s, 3 * W / 4, 24);
  canvas.setFont(&fonts::FreeSans9pt7b);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.drawString("phones near", W / 4, 56);
  canvas.drawString("in range", 3 * W / 4, 56);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_DARKGREY);
  uint32_t up = now / 1000;
  if (up < WINDOW_S[windowI]) snprintf(s, sizeof s, "in %lu:%02lu so far", up / 60, up % 60);
  else snprintf(s, sizeof s, "in the last %s", WINDOW_NAME[windowI]);
  canvas.drawString(s, W / 2, 74);
  canvas.setTextColor(TFT_LIGHTGREY);
  canvas.setFont(&fonts::Font2);
  canvas.setTextDatum(middle_left);
  snprintf(s, sizeof s, "Random addresses: %d, as %d phones", c.randomAddrs, c.groups);
  canvas.drawString(s, 8, 92);
  int lastMin = 0;
  for (int i = 0; i < 6; i++) lastMin += bars[(barNow - i + BARS) % BARS];
  snprintf(s, sizeof s, "Probe requests: %d a minute", lastMin);
  canvas.drawString(s, 8, 108);
  snprintf(s, sizeof s, "Other devices (fixed address): %d", c.fixed);
  canvas.drawString(s, 8, 124);
  // Which: wrapped onto up to three lines, in grey.
  static char sum[400];
  otherSummary(WINDOW_S[windowI], false, now, sum, sizeof sum);
  canvas.setTextColor(TFT_DARKGREY);
  const char *rest = sum;
  for (int line = 0; line < 3 && *rest; line++) {
    char l[80];
    int n = 0, fit = 0;
    while (rest[n] && n < 79) {                // the longest run, ending at a word, that fits
      n++;
      memcpy(l, rest, n);
      l[n] = 0;
      if (canvas.textWidth(l) > W - 16) break;
      if (!rest[n] || rest[n] == ' ') fit = n;
    }
    if (!fit) fit = n;
    memcpy(l, rest, fit);
    l[fit] = 0;
    if (line == 2 && rest[fit]) strcpy(l + max(0, fit - 3), "...");
    canvas.drawString(l, 8, 140 + 15 * line);
    rest += fit;
    while (*rest == ' ') rest++;
  }
  // Probe requests every 10 s, last 5 minutes, oldest on the left.
  int gy = 178, gh = 40, top = 1;
  for (int i = 0; i < BARS; i++) top = max(top, bars[i]);
  canvas.drawRect(0, gy, W, gh, 0x2104);
  for (int i = 0; i < BARS; i++) {
    int v = bars[(barNow + 1 + i) % BARS], bh = v * (gh - 4) / top;
    int x = 2 + i * (W - 4) / BARS, bw = (W - 4) / BARS - 2;
    canvas.fillRect(x, gy + gh - 2 - bh, bw, bh, TFT_CYAN);
  }
  canvas.pushSprite(0, AREA_Y);
}

static void screenshot() {
  static uint16_t row[320];
  Serial.printf("SHOT %d %d\n", W, H);
  for (int y = 0; y < H; y++) {
    M5.Display.readRect(0, y, W, 1, row);
    Serial.write((const uint8_t *)row, W * 2);
  }
  Serial.flush();
}

// ---- input -------------------------------------------------------------------------------
static int fakeX = -1, fakeY = -1;              // "tap X Y" over serial: a touch there
static bool logging, listing;
static bool clicked(int &x, int &y) {
  static char line[24];
  static int len;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line[len] = 0;
      if (!strcmp(line, "shot")) screenshot();
      if (!strcmp(line, "log")) logging = !logging;
      if (!strcmp(line, "list")) listing = true;
      if (!strncmp(line, "tap ", 4)) sscanf(line + 4, "%d %d", &fakeX, &fakeY);
      len = 0;
    } else if (len < 23) line[len++] = c;
  }
  M5.update();
  if (fakeX >= 0) { x = fakeX; y = fakeY; fakeX = -1; return true; }
  auto t = M5.Touch.getDetail();
  if (!t.wasClicked()) return false;
  x = t.x;
  y = t.y;
  return true;
}

// ---- main ----------------------------------------------------------------------------------
void setup() {
  M5.begin();
  Serial.begin(115200);
  M5.Display.setRotation(1);                    // portrait on the CoreS3, as the other demos
  W = M5.Display.width();
  H = M5.Display.height();
  M5.Display.fillScreen(TFT_BLACK);
  canvas.setPsram(true);
  canvas.createSprite(W, AREA_H);
  salt = esp_random();
  probes = xQueueCreate(256, sizeof(Probe));
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  wifi_promiscuous_filter_t f = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
  esp_wifi_set_promiscuous_filter(&f);
  esp_wifi_set_promiscuous_rx_cb(onFrame);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(CHANNELS[0], WIFI_SECOND_CHAN_NONE);
  drawTop("Wi-Fi phone counter", "Listening only. Nothing is kept.");
  drawButtons();
}

void loop() {
  uint32_t now = millis();
  static uint32_t lastHop, lastBar, lastDraw, lastLog;
  static int hop;
  if (now - lastHop >= HOP_MS) {
    lastHop = now;
    hop = (hop + 1) % sizeof CHANNELS;
    esp_wifi_set_channel(CHANNELS[hop], WIFI_SECOND_CHAN_NONE);
  }
  if (now - lastBar >= BAR_MS) {
    lastBar = now;
    barNow = (barNow + 1) % BARS;
    bars[barNow] = 0;
    forget(devices, now);
    forget(randomAddrs, now);
    forget(prints, now);
  }
  Probe p;
  while (xQueueReceive(probes, &p, 0)) {
    bars[barNow]++;
    if (!p.random) {
      Seen &d = note(devices, p.addr, false, p.rssi, now);
      d.maker = makerOf(p.oui);
      d.oui = p.oui;
      if (p.model[0]) strcpy(d.model, p.model);
      if (p.category) d.category = p.category;
      continue;
    }
    Seen *a = find(randomAddrs, p.addr), *f = find(prints, p.fp);
    uint32_t g = a ? a->group : f ? f->group : p.fp;
    note(randomAddrs, p.addr, true, p.rssi, now).group = g;
    note(prints, p.fp, true, p.rssi, now).group = g;
    note(devices, g, true, p.rssi, now);
  }
  int x, y;
  if (clicked(x, y) && y >= BTN_Y) {
    windowI = (windowI + 1) % 3;
    drawButtons();
    lastDraw = 0;
  }
  if (now - lastDraw >= 1000) {
    lastDraw = now;
    drawArea(now);
  }
  if (listing) {                                // the other devices, strongest first; no addresses
    listing = false;
    Serial.println("LIST");
    bool done[MAXSEEN] = {};
    for (;;) {
      int b = -1;
      for (int i = 0; i < devices.n; i++)
        if (!done[i] && !devices.e[i].random && (b < 0 || devices.e[i].rssi > devices.e[b].rssi)) b = i;
      if (b < 0) break;
      done[b] = true;
      const Seen &s = devices.e[b];
      char d[40];
      describe(s, d, sizeof d);
      if (s.maker < 0) {                        // the maker part only, to look up by hand
        int o = strlen(d);
        snprintf(d + o, sizeof d - o, " (%02X:%02X:%02X)", (unsigned)(s.oui >> 16), (unsigned)(s.oui >> 8 & 0xFF),
                 (unsigned)(s.oui & 0xFF));
      }
      Serial.printf("  %-34s %4d dBm  %3lu s ago\n", d, s.rssi, (unsigned long)(now - s.last) / 1000);
    }
    Serial.println("END");
  }
  if (logging && now - lastLog >= 10000) {
    lastLog = now;
    for (int i = 0; i < 3; i++)
      for (int n = 0; n < 2; n++) {
        Counts c = count(WINDOW_S[i], n, now);
        Serial.printf("%s %s: phones %d (from %d random addresses) other %d%s", WINDOW_NAME[i], n ? "near" : "all",
                      c.groups, c.randomAddrs, c.fixed, i == 2 && n ? "\n" : " | ");
      }
  }
  delay(5);
}
