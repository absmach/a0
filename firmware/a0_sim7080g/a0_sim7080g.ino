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
// J3-3          | GPIO16   | TX  (modem TX -> ESP32 RX, via U1 level shift)
// J3-4          | GPIO17   | RX  (ESP32 TX -> modem RX, via U1 level shift)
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
// A 1100 ms pulse sits inside the ON-only window.
//
// IMPORTANT: build with "USB CDC On Boot = Enabled". Otherwise Serial binds
// to UART0 on GPIO16/17 and fights the modem for the same two pins.

#define MODEM_RX_PIN  16   // ESP32 RX <- modem TX
#define MODEM_TX_PIN  17   // ESP32 TX -> modem RX
#define PWRKEY_PIN    1    // GPIO1 -> Q2 base via R11 (HIGH asserts PWRKEY)
#define MODEM_BAUD    115200

HardwareSerial Modem(1);

// U1's VCCA comes from the modem's VDD_EXT (1.8 V), so GPIO16 idles HIGH
// while the modem is on, and reads LOW when the modem is off/unpowered.
static bool modemIsOn() {
  pinMode(MODEM_RX_PIN, INPUT);
  return digitalRead(MODEM_RX_PIN) == HIGH;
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

static void modemPowerOn() {
  if (modemIsOn()) {
    Serial.println("Modem already ON - skipping PWRKEY pulse (it is a toggle).");
    return;
  }
  Serial.println("Powering on modem...");
  pulsePwrKey();
  Serial.println("Waiting 4.5 s for UART to come up...");
  delay(4500);
}

static void modemPowerOff() {
  if (!modemIsOn()) {
    Serial.println("Modem already OFF.");
    return;
  }
  Serial.println("Powering off modem...");
  pulsePwrKey();
  delay(2000);  // Toff-on: gap before it can be powered on again
}

// Flush stale bytes, send a command, collect the reply until OK/ERROR.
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

// Shipped default is autobaud (0 bps), so a few "AT" strings are needed
// before the modem locks onto 115200 and answers.
static bool waitReady(uint8_t attempts = 10) {
  for (uint8_t i = 1; i <= attempts; i++) {
    String reply = sendAT("AT", 1000);
    if (reply.indexOf("OK") >= 0) {
      Serial.printf("  AT sync on attempt %u\n", i);
      return true;
    }
    delay(300);
  }
  return false;
}

static void runDiagnostics() {
  Serial.println("\n--- Modem diagnostics ---");
  sendAT("ATE0");                                  // echo off for clean output
  Serial.println("  ATI     : " + sendAT("ATI", 2000));
  Serial.println("  CGMI    : " + sendAT("AT+CGMI", 2000));   // manufacturer
  Serial.println("  CGMM    : " + sendAT("AT+CGMM", 2000));   // model
  Serial.println("  CGMR    : " + sendAT("AT+CGMR", 2000));   // firmware rev
  Serial.println("  CIMI    : " + sendAT("AT+CIMI", 3000));   // IMSI (SIM present?)
  Serial.println("  CCID    : " + sendAT("AT+CCID", 3000));   // SIM ICCID
  Serial.println("  CPIN?   : " + sendAT("AT+CPIN?", 2000));  // SIM ready?
  Serial.println("  CSQ     : " + sendAT("AT+CSQ", 2000));    // signal quality
  Serial.println("  CGATT?  : " + sendAT("AT+CGATT?", 3000)); // PS attached?
  Serial.println("  COPS?   : " + sendAT("AT+COPS?", 5000));  // operator
}

static void printHelp() {
  Serial.println();
  Serial.println("Commands:");
  Serial.println("  on      - power modem on (PWRKEY pulse)");
  Serial.println("  off     - power modem off (PWRKEY pulse)");
  Serial.println("  info    - run AT diagnostics");
  Serial.println("  at      - probe AT at current baud");
  Serial.println("  raw ... - send a raw AT command, e.g. raw AT+CSQ");
  Serial.println("  ?       - this help");
  Serial.println("Anything else is sent to the modem as an AT command.");
  Serial.println();
}

void setup() {
  Serial.begin(115200);
  while (!Serial) delay(10);
  delay(1000);

  Modem.begin(MODEM_BAUD, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  pinMode(MODEM_RX_PIN, INPUT);  // keep UART0's driver off this pin

  Serial.println();
  Serial.println("========================================");
  Serial.println(" A0 / SIM7080G bring-up test");
  Serial.println("========================================");
  Serial.printf("Modem line (GPIO16): %s\n", modemIsOn() ? "HIGH (ON)" : "LOW (OFF)");

  modemPowerOn();

  if (!waitReady()) {
    Serial.println("\nNo AT response. Check:");
    Serial.println("  - 5V/2A supply (USB alone is not enough for TX bursts)");
    Serial.println("  - SIM card seated, antenna connected");
    Serial.println("  - J1/J3 seated on MiBUS1, switch U1 on MiBUS1 side");
    Serial.println("  - Q2 fitted, R11/R12 populated, PWRKEY < 0.4 V while asserted");
    Serial.println("Type 'on' or 'off' to toggle power, 'at' to retry.\n");
  } else {
    Serial.println("\nModem is up.");
    runDiagnostics();
  }
  printHelp();
}

void loop() {
  // Always forward modem output so URCs are visible.
  while (Modem.available()) Serial.write(Modem.read());

  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd.equalsIgnoreCase("on")) {
      modemPowerOn();
      Serial.println(waitReady() ? "Modem is up." : "Still no response.");
    } else if (cmd.equalsIgnoreCase("off")) {
      modemPowerOff();
    } else if (cmd.equalsIgnoreCase("info")) {
      runDiagnostics();
    } else if (cmd.equalsIgnoreCase("at")) {
      Serial.println(waitReady(5) ? "OK" : "No response");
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
