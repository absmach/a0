// A0 (ESP32-C6) <-> SIM7080G bring-up test.
//
// Pinout and PWRKEY circuit verified from:
//   a0/a0.kicad_sch                      (A0 carrier board)
//   modules/sim7080g/sim7080g.kicad_sch  (SIM7080G module, rev v0.5.1)
//
// MiBUS1 header | ESP32-C6 | SIM7080G module
// --------------|----------|------------------
// J1-1          | GPIO14 * | DTR
// J1-2          | GPIO1    | PWRKEY (via Q2)
// J1-3          | GPIO2    | RTS (jumper JP2 on module)
// J1-7/J3-8     | 3V3/GND  | VCC/GND
// J3-1          | GPIO3    | RING
// J3-2          | GPIO0    | CTS (jumper JP3 on module)
// J3-3          | GPIO16   | modem RX  (ESP32 TX -> modem, via U1 shift)
// J3-4          | GPIO17   | modem TX  (modem -> ESP32 RX, via U1 shift)
//
// NOTE: verified from a0/esp32-c6.kicad_sch: GPIO16 = U0TXD (pin 31),
// GPIO17 = U0RXD (pin 30). MiBUS1_RX label on J3.3 is the *modem's* RX,
// wired to ESP32 TX; MiBUS1_TX on J3.4 is the modem's TX, wired to ESP32 RX.
//
// * GPIO14 reaches MiBUS1 through the U1 slide switch on A0; set it to the
//   MiBUS1 side or DTR floats. DTR/RTS/CTS are unused here.
//
// PWRKEY circuit on the module (rev v0.5.1):
//   J1.2 -> R11 4.7K -> Q2 base (MMBT3904)
//                       R12 47K from base to GND (keeps Q2 off at power-up)
//                       Q2 collector -> PWRKEY (U2 pin 39)
//                       Q2 emitter -> GND, D5 (ESD9B5.0ST5G) clamps PWRKEY
//   GPIO1 HIGH turns Q2 on and pulls PWRKEY low (asserted);
//   GPIO1 LOW releases PWRKEY back to its internal ~1.5 V pull-up.
//
// SIM7080G hardware design timings (v1.04):
//   Ton        1.0 s min / 12.6 s max   PWRKEY low -> power ON
//   Toff       1.2 s min                PWRKEY low -> power OFF
//   Ton(uart)  1.8 s min                power-on -> UART ready
//   Toff-on    2.0 s min                gap between power-off and power-on
//
// IMPORTANT: build with "USB CDC On Boot = Enabled". Otherwise Serial binds
// to UART0 on GPIO16/17 and fights the modem for the same two pins.
//
// NOTE: do not use digitalRead(GPIO16) as a modem power indicator. With UART1
// owning the pin it just reads the idle-high UART line, not the modem state.
// Power state is probed with AT instead.

#define MODEM_RX_PIN  17   // ESP32 RX <- modem TX (J3.4 / MiBUS1_TX)
#define MODEM_TX_PIN  16   // ESP32 TX -> modem RX (J3.3 / MiBUS1_RX)
#define PWRKEY_PIN    1
#define MODEM_BAUD    115200

HardwareSerial Modem(1);

static uint32_t g_baud = MODEM_BAUD;
static bool g_modemUp = false;
static String g_simPin = "";       // set at runtime with: pin <pin>

// Flush stale bytes, send a command, collect reply until OK/ERROR.
static String sendAT(const String &cmd, uint32_t timeoutMs = 2000) {
  while (Modem.available()) Modem.read();
  Modem.print(cmd);
  Modem.print("\r\n");

  String reply;
  uint32_t start = millis();
  while (millis() - start < timeoutMs) {
    while (Modem.available()) reply += (char)Modem.read();
    if (reply.indexOf("OK") >= 0 || reply.indexOf("ERROR") >= 0) break;
  }
  reply.trim();
  return reply;
}

// Autobaud is the shipped default: a few "AT" pulses are needed before the
// modem locks on and answers.
static bool probeAT(uint8_t attempts = 4) {
  for (uint8_t i = 0; i < attempts; i++) {
    if (sendAT("AT", 800).indexOf("OK") >= 0) return true;
    delay(200);
  }
  return false;
}

static void setBaud(uint32_t baud) {
  if (baud == g_baud && Modem) return;
  Modem.end();
  delay(50);
  Modem.begin(baud, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  g_baud = baud;
  delay(100);
}

static void baudScan() {
  static const uint32_t kBauds[] = {115200, 9600, 19200, 38400, 57600, 230400};
  Serial.println("\n=== BAUD SCAN ===");
  for (uint8_t i = 0; i < sizeof(kBauds) / sizeof(kBauds[0]); i++) {
    Serial.printf("  %lu bps ... ", (unsigned long)kBauds[i]);
    setBaud(kBauds[i]);
    if (probeAT(3)) {
      Serial.println("OK");
      return;
    }
    Serial.println("no response");
  }
  Serial.println("Nothing responded. Restoring 115200.");
  setBaud(MODEM_BAUD);
}

static void pulsePwrKey() {
  Serial.println("  PWRKEY: assert (GPIO1 HIGH) for 1100 ms");
  pinMode(PWRKEY_PIN, OUTPUT);
  digitalWrite(PWRKEY_PIN, LOW);   // idle
  delay(100);
  digitalWrite(PWRKEY_PIN, HIGH);  // Q2 on -> PWRKEY low
  delay(1100);                     // inside Ton 1.0s..Toff 1.2s window
  digitalWrite(PWRKEY_PIN, LOW);   // release
  Serial.println("  PWRKEY: released");
}

// PWRKEY is a toggle: pulsing an ON modem turns it OFF. Probe first.
static void modemOn() {
  if (g_modemUp) {
    Serial.println("Modem already answers AT - nothing to do.");
    return;
  }
  Serial.println("Powering on modem...");
  pulsePwrKey();
  Serial.println("Waiting 4.5 s for UART...");
  delay(4500);
  g_modemUp = probeAT(10);
  Serial.println(g_modemUp ? "Modem is up." : "Still no AT response.");
  if (g_modemUp) unlockSIM();
}

static void modemOff() {
  if (!g_modemUp) {
    Serial.println("Modem is not answering AT - maybe already off.");
    return;
  }
  Serial.println("Powering off modem...");
  pulsePwrKey();
  g_modemUp = false;
  delay(2000);  // Toff-on gap before it can be powered on again
}

static void runDiagnostics() {
  if (!g_modemUp && !probeAT(5)) {
    Serial.println("Modem not responding - run 'on' or 'scan' first.");
    return;
  }
  g_modemUp = true;
  Serial.println("\n--- Modem diagnostics ---");
  unlockSIM();
  sendAT("ATE0");
  Serial.println("  ATI     : " + sendAT("ATI", 2000));
  Serial.println("  CGMI    : " + sendAT("AT+CGMI", 2000));
  Serial.println("  CGMM    : " + sendAT("AT+CGMM", 2000));
  Serial.println("  CGMR    : " + sendAT("AT+CGMR", 2000));
  Serial.println("  CIMI    : " + sendAT("AT+CIMI", 3000));
  Serial.println("  CCID    : " + sendAT("AT+CCID", 3000));
  Serial.println("  CPIN?   : " + sendAT("AT+CPIN?", 2000));
  Serial.println("  CSQ     : " + sendAT("AT+CSQ", 2000));
  Serial.println("  CGATT?  : " + sendAT("AT+CGATT?", 3000));
  Serial.println("  COPS?   : " + sendAT("AT+COPS?", 5000));
}

// Unlock the SIM if it asks for a PIN. The modem only allows a few attempts
// before the SIM is blocked (needs a PUK), so try the configured PIN once.
static bool unlockSIM() {
  String cpin = sendAT("AT+CPIN?", 2000);
  if (cpin.indexOf("READY") >= 0) {
    Serial.println("  SIM ready.");
    return true;
  }
  if (cpin.indexOf("SIM PIN") < 0) {
    Serial.println("  SIM state: " + cpin);
    return false;
  }

  if (g_simPin.length() == 0) {
    Serial.println("  SIM is PIN-locked. Set the PIN first with: pin <pin>");
    return false;
  }
  Serial.println("  SIM asks for PIN - sending configured PIN...");
  String r = sendAT("AT+CPIN=" + g_simPin, 3000);
  delay(2000);
  cpin = sendAT("AT+CPIN?", 2000);
  if (cpin.indexOf("READY") >= 0) {
    Serial.println("  SIM unlocked and ready.");
    return true;
  }
  Serial.println("  Unlock failed (" + r + " / " + cpin + "). Check PIN with 'pin <pin>'.");
  return false;
}

// Check CS (circuit-switched) network registration — this is what SMS needs.
// CREG: <mode>,<stat>  stat 1 = registered home, 5 = roaming.
static bool networkRegistered(uint32_t waitMs = 0) {
  uint32_t start = millis();
  do {
    String reg = sendAT("AT+CREG?", 2000);
    if (reg.indexOf(",1") >= 0 || reg.indexOf(",5") >= 0) {
      Serial.println("  CREG: " + reg + "  (registered)");
      return true;
    }
    if (waitMs == 0) {
      Serial.println("  CREG: " + reg + "  (not registered)");
      return false;
    }
    delay(2000);
  } while (millis() - start < waitMs);
  Serial.println("  CREG: registration timed out");
  return false;
}

static void netInfo() {
  Serial.println("\n--- Network status ---");
  unlockSIM();
  Serial.println("  CSQ    : " + sendAT("AT+CSQ", 2000));
  Serial.println("  CREG?  : " + sendAT("AT+CREG?", 2000));
  Serial.println("  COPS?  : " + sendAT("AT+COPS?", 5000));
  if (!networkRegistered()) {
    Serial.println("  Waiting up to 30 s for registration...");
    if (networkRegistered(30000)) {
      Serial.println("  Registered. Ready for SMS.");
    } else {
      Serial.println("  Not registered — SMS will likely fail.");
    }
  }
}

// Poll GNSS for a position fix. Needs a clear sky view (outdoors/window).
// +CGNSINF fields: run,fix,utc,lat,lon,alt,speed,course,mode,...,sats,...
static void testGNSS() {
  Serial.println("\n--- GNSS Test ---");
  sendAT("AT+CGNSPWR=1", 2000);             // GNSS on
  sendAT("AT+CGNSMOD=1,1,0,0,0", 2000);      // GPS+GLONASS
  delay(1000);

  for (int i = 0; i < 20; i++) {
    String r = sendAT("AT+CGNSINF", 2000);
    if (!r.startsWith("+CGNSINF")) r = sendAT("AT+CGNSINF", 2000);
    if (r.startsWith("+CGNSINF")) {
      String v = r.substring(r.indexOf(':') + 1);
      v.trim();
      // Field boundaries
      int f[16]; uint8_t n = 0;
      for (int k = 0; k < (int)v.length() && n < 16; k++) {
        if (v.charAt(k) == ',') f[n++] = k;
      }
      if (n >= 9) {
        String fix = v.substring(f[0] + 1, f[1]);   // field 1
        String utc = v.substring(f[1] + 1, f[2]);   // field 2
        String lat = v.substring(f[2] + 1, f[3]);   // field 3
        String lon = v.substring(f[3] + 1, f[4]);   // field 4
        String alt = v.substring(f[4] + 1, f[5]);   // field 5
        Serial.printf("  [%02d] fix=%s UTC=%s lat=%s lon=%s alt=%sm\n",
                      i, fix.c_str(), utc.c_str(), lat.c_str(),
                      lon.c_str(), alt.c_str());
        if (fix == "1") {
          Serial.println("\n*** GNSS FIX ACQUIRED ***");
          Serial.println("  Lat/Lon/Alt: " + lat + ", " + lon + ", " + alt + " m");
          return;
        }
      }
    }
    delay(3000);
  }
  Serial.println("  No fix — move outdoors / near a window with clear sky view.");
}

// Send an SMS in text mode. PWRKEY/network must be up first.
// Returns true if the modem reports the message was sent (+CMGS: n / OK).
static bool sendSMS(const String &number, const String &text) {
  if (number.length() == 0 || text.length() == 0) {
    Serial.println("Usage: sms <number> <message>");
    return false;
  }

  // Text mode + GSM charset (plain ASCII messages).
  if (sendAT("AT+CMGF=1", 2000).indexOf("OK") < 0) {
    Serial.println("Failed to set SMS text mode (AT+CMGF=1).");
    return false;
  }
  sendAT("AT+CSCS=\"GSM\"", 2000);

  // Make sure the SIM is unlocked, then check signal.
  if (!unlockSIM()) {
    Serial.println("WARNING: SIM not ready - SMS will fail.");
  }
  String csq = sendAT("AT+CSQ", 2000);
  Serial.println("  Signal: " + csq);
  if (csq.indexOf("99,99") >= 0) {
    Serial.println("WARNING: no signal — connect the RF_ANT antenna.");
  }

  // Send the message: command, wait for '>' prompt, then text + Ctrl+Z.
  while (Modem.available()) Modem.read();
  Modem.print("AT+CMGS=\"");
  Modem.print(number);
  Modem.println("\"");

  bool prompt = false;
  String pre = "";
  uint32_t start = millis();
  while (millis() - start < 5000) {
    while (Modem.available()) {
      char c = (char)Modem.read();
      pre += c;
      if (c == '>') { prompt = true; break; }
    }
    if (prompt) break;
  }
  if (!prompt) {
    Serial.println("No '>' prompt from modem: " + pre);
    return false;
  }

  Modem.print(text);
  Modem.write(0x1A);  // Ctrl+Z = submit

  String reply = "";
  start = millis();
  while (millis() - start < 30000) {
    while (Modem.available()) reply += (char)Modem.read();
    if (reply.indexOf("OK") >= 0 || reply.indexOf("ERROR") >= 0) break;
  }
  reply.trim();
  Serial.println("  Result: " + reply);
  return reply.indexOf("OK") >= 0;
}

static void printHelp() {
  Serial.println();
  Serial.println("Commands:");
  Serial.println("  on      - probe AT; if silent, pulse PWRKEY to power on");
  Serial.println("  off     - pulse PWRKEY to power off (only if answering)");
  Serial.println("  info    - run AT diagnostics");
  Serial.println("  scan    - sweep baud rates looking for AT");
  Serial.println("  pwr     - force a PWRKEY pulse (toggle, no probe)");
  Serial.println("  net     - check signal + wait for network registration");
  Serial.println("  gnss    - power on GNSS and wait for a position fix");
  Serial.println("  pin <n> - set SIM PIN (currently " + g_simPin + ")");
  Serial.println("  sms <number> <message> - send an SMS, e.g.");
  Serial.println("            sms +1234567890 Hello from S0");
  Serial.println("  raw ... - send raw AT, e.g. raw AT+CSQ");
  Serial.println("  ?       - this help");
  Serial.println("Anything else is sent to the modem as an AT command.");
  Serial.println();
}

void setup() {
  Serial.begin(115200);
  uint32_t serialWait = millis();
  while (!Serial && millis() - serialWait < 3000) delay(10);
  delay(1000);

  esp_log_level_set("*", ESP_LOG_WARN);

  Modem.begin(MODEM_BAUD, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);

  Serial.println();
  Serial.println("========================================");
  Serial.println(" A0 / SIM7080G bring-up test");
  Serial.println("========================================");

  g_modemUp = probeAT(10);
  if (g_modemUp) {
    Serial.println("Modem already answers AT.");
    unlockSIM();
    runDiagnostics();
  } else {
    Serial.println("No AT answer at boot. Pulsing PWRKEY...");
    pulsePwrKey();
    Serial.println("Waiting 4.5 s for UART...");
    delay(4500);
    g_modemUp = probeAT(10);
    if (g_modemUp) {
      Serial.println("Modem is up.");
      unlockSIM();
      runDiagnostics();
    } else {
      Serial.println("\nNo AT response yet. Try: scan, on, pwr, or check:");
      Serial.println("  - 5V/2A supply (USB alone is not enough for TX bursts)");
      Serial.println("  - SIM card seated, antenna connected");
      Serial.println("  - J1/J3 seated on MiBUS1, switch U1 on MiBUS1 side");
      Serial.println("  - Q2/R11/R12 populated, PWRKEY < 0.4 V while asserted");
    }
  }
  printHelp();
}

void loop() {
  while (Modem.available()) Serial.write(Modem.read());

  static uint32_t lastBeat = 0;
  if (millis() - lastBeat >= 5000) {
    lastBeat = millis();
    Serial.printf("[alive | AT %s | %lu bps | type ? for help]\n",
                  g_modemUp ? "OK" : "--", (unsigned long)g_baud);
  }

  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd.equalsIgnoreCase("on")) {
      modemOn();
    } else if (cmd.equalsIgnoreCase("off")) {
      modemOff();
    } else if (cmd.equalsIgnoreCase("info")) {
      runDiagnostics();
    } else if (cmd.equalsIgnoreCase("scan")) {
      baudScan();
      g_modemUp = probeAT(5);
    } else if (cmd.equalsIgnoreCase("pwr")) {
      pulsePwrKey();
      delay(4500);
      g_modemUp = probeAT(5);
      if (g_modemUp) unlockSIM();
    } else if (cmd.equalsIgnoreCase("net")) {
      if (!g_modemUp && !probeAT(5)) {
        Serial.println("Modem not answering AT — power it on first ('on').");
      } else {
        g_modemUp = true;
        netInfo();
      }
    } else if (cmd.equalsIgnoreCase("gnss")) {
      if (!g_modemUp && !probeAT(5)) {
        Serial.println("Modem not answering AT — power it on first ('on').");
      } else {
        g_modemUp = true;
        testGNSS();
      }
    } else if (cmd.length() > 3 && cmd.substring(0, 3).equalsIgnoreCase("pin")) {
      String p = cmd.substring(3);
      p.trim();
      if (p.length()) {
        g_simPin = p;
        Serial.println("SIM PIN set to: " + g_simPin);
      } else {
        Serial.println("Usage: pin <pin>   (currently " + g_simPin + ")");
      }
    } else if (cmd.length() > 3 && cmd.substring(0, 3).equalsIgnoreCase("sms")) {
      // sms <number> <message> — number is the first token after "sms".
      String rest = cmd.substring(3);
      rest.trim();
      int sp = rest.indexOf(' ');
      if (sp < 0) {
        Serial.println("Usage: sms <number> <message>");
      } else {
        String number = rest.substring(0, sp);
        number.trim();
        String message = rest.substring(sp + 1);
        message.trim();
        if (!g_modemUp && !probeAT(5)) {
          Serial.println("Modem not answering AT — power it on first ('on').");
        } else {
          g_modemUp = true;
          sendSMS(number, message);
        }
      }
    } else if (cmd.equalsIgnoreCase("?")) {
      printHelp();
    } else if (cmd.length() > 4 && cmd.substring(0, 4).equalsIgnoreCase("raw")) {
      String raw = cmd.substring(4);
      raw.trim();
      if (raw.length()) Serial.println(sendAT(raw, 5000));
    } else if (cmd.length() > 0) {
      Serial.println(sendAT(cmd, 5000));
    }
  }
}
