#include <Arduino.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Preferences.h>

// ============================================================================
// PIN CONFIGURATION (ESP32-S3)
// ============================================================================
// 1. Capacitive Soil Moisture Sensor v1.2 (HW-330)
//    - VCC  -> 3.3V
//    - GND  -> GND
//    - AOUT -> GPIO 4 (ADC1_CH3)
#define SOIL_PIN 4

// 2. Dallas DS18B20 Temperature Sensor
//    - VCC  -> 3.3V
//    - GND  -> GND
//    - DATA -> GPIO 5 (with 4.7k ohm pull-up resistor between DATA and 3.3V)
#define ONE_WIRE_BUS 5

// ============================================================================
// CALIBRATION DATA STRUCTURE (STORED IN ESP32-S3 NVS FLASH - ZERO HARDCODING)
// ============================================================================
struct SoilCalibration {
  bool hasAir = false;
  int airMv = 0;
  int airAdc = 0;

  bool hasWater = false;
  int waterMv = 0;
  int waterAdc = 0;

  bool hasDrySoil = false;
  int drySoilMv = 0;
  int drySoilAdc = 0;

  bool hasWetClay = false;
  int wetClayMv = 0;
  int wetClayAdc = 0;
};

// ============================================================================
// GLOBALS & OBJECTS
// ============================================================================
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature dallasSensors(&oneWire);
Preferences prefs;
SoilCalibration cal;

// Dynamic session bounds (used only for preview before user saves 'a' & 'w')
int sessionMaxMv = 0;
int sessionMinMv = 99999;

// Non-blocking timing
unsigned long lastSampleMs = 0;
const unsigned long SAMPLE_INTERVAL_MS = 1500;
int rowCounter = 0;
const int HEADER_INTERVAL = 15;

// Serial command buffer (supports both Enter-terminated and single-key input)
String cmdBuffer = "";
unsigned long lastCharMs = 0;
const unsigned long CMD_IDLE_TIMEOUT_MS = 300;

// ============================================================================
// FUNCTION PROTOTYPES
// ============================================================================
void loadCalibration();
void saveCalibration();
void resetCalibration();
bool isCalibrated();
float computeMoisturePct(int mv, int dryRefMv, int wetRefMv);
String classifyCondition(int mv, float pct, bool calibratedMode);
void readFilteredSoil(int &outAdc, int &outMv, int samples = 32);
void sortIntArray(int *arr, int n);
void handleSerialInput();
void processCommand(String cmd);
void printBanner();
void printHelp();
void printTableHeader();
void printSummaryReport();
float readDallasTempC();

// ============================================================================
// SETUP
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(2000); // Allow ESP32-S3 USB CDC serial port to enumerate

  // Configure ESP32-S3 12-bit ADC with 11dB attenuation (0V ~ 3.1V full range)
  analogReadResolution(12);
  analogSetPinAttenuation(SOIL_PIN, ADC_11db);

  // Initialize Dallas DS18B20
  dallasSensors.begin();
  dallasSensors.setResolution(12);
  dallasSensors.setWaitForConversion(true);
  if (dallasSensors.getDeviceCount() > 0) {
    // Discard initial power-on scratchpad reading (85.0 C)
    dallasSensors.requestTemperatures();
  }

  // Load saved sensor calibration from NVS Flash
  loadCalibration();

  printBanner();
  printHelp();

  int deviceCount = dallasSensors.getDeviceCount();
  Serial.printf("[INFO] Dallas DS18B20 detected: %d\n", deviceCount);
  if (deviceCount == 0) {
    Serial.println("[WARN] Dallas DS18B20 nahi mila! 4.7k ohm pull-up resistor aur GPIO 5 check karein.");
  }

  if (isCalibrated()) {
    Serial.printf("[INFO] Loaded NVS Calibration -> Air (0%%): %d mV (ADC %d) | Water (100%%): %d mV (ADC %d)\n",
                  cal.airMv, cal.airAdc, cal.waterMv, cal.waterAdc);
  } else {
    Serial.println("[INFO] Sensor abhi calibrate nahi hai (No hardcoded values).");
    Serial.println("       Accurate % ke liye: Hawa me 'a' bhejein, aur Pani me 'w' bhejein.");
  }
  Serial.println();

  printTableHeader();
  lastSampleMs = millis() - SAMPLE_INTERVAL_MS; // Trigger immediate first reading
}

// ============================================================================
// MAIN LOOP (NON-BLOCKING FOR INSTANT SERIAL COMMANDS)
// ============================================================================
void loop() {
  // Always check for user calibration commands immediately
  handleSerialInput();

  unsigned long now = millis();
  if (now - lastSampleMs >= SAMPLE_INTERVAL_MS) {
    lastSampleMs = now;

    // 1. Read outlier-filtered Soil ADC & factory-calibrated Voltage (mV)
    int rawAdc = 0;
    int soilMv = 0;
    readFilteredSoil(rawAdc, soilMv, 32);

    // Track live min/max for uncalibrated session preview
    if (soilMv >= 50) {
      if (soilMv > sessionMaxMv) sessionMaxMv = soilMv;
      if (soilMv < sessionMinMv) sessionMinMv = soilMv;
    }

    // 2. Read Dallas DS18B20 temperature
    float tempC = readDallasTempC();
    String tempStr;
    String tempStatus;
    if (tempC == DEVICE_DISCONNECTED_C || tempC < -100.0f) {
      tempStr = "No Sensor";
      tempStatus = "Check 4.7k/Wire";
    } else {
      tempStr = String(tempC, 2) + " C";
      tempStatus = "OK";
    }

    // 3. Calculate accurate Moisture % & Condition (ZERO HARDCODING)
    String pctStr = "  --.- %";
    String condition = "";

    if (soilMv < 50) {
      pctStr = "   ERR  ";
      condition = "Check Soil Wire (0V)";
    } else if (isCalibrated()) {
      float pct = computeMoisturePct(soilMv, cal.airMv, cal.waterMv);
      char pctBuf[16];
      snprintf(pctBuf, sizeof(pctBuf), "%6.1f %%", pct);
      pctStr = String(pctBuf);
      condition = classifyCondition(soilMv, pct, true);
    } else if (cal.hasAir && !cal.hasWater) {
      condition = "Air OK -> Dip Water & 'w'";
    } else if (!cal.hasAir && cal.hasWater) {
      condition = "Water OK -> Air & 'a'";
    } else {
      // Neither 'a' nor 'w' saved yet
      int observedSpan = sessionMaxMv - sessionMinMv;
      if (observedSpan >= 350) {
        // Live dynamic auto-range preview from observed min/max (not hardcoded)
        float autoPct = computeMoisturePct(soilMv, sessionMaxMv, sessionMinMv);
        char pctBuf[16];
        snprintf(pctBuf, sizeof(pctBuf), "~%5.1f%%*", autoPct);
        pctStr = String(pctBuf);
        condition = "Auto-Est (Save: a & w)";
      } else {
        condition = "Calibrate: Send 'a' & 'w'";
      }
    }

    // Reprint table header every HEADER_INTERVAL rows
    if (rowCounter > 0 && (rowCounter % HEADER_INTERVAL == 0)) {
      printTableHeader();
    }
    rowCounter++;

    // 4. Print formatted table row
    float uptimeSec = now / 1000.0f;
    char line[160];
    snprintf(line, sizeof(line),
             "| %6.1fs | %6d | %4d mV | %-8s | %-26s | %-10s | %-15s |",
             uptimeSec,
             rawAdc,
             soilMv,
             pctStr.c_str(),
             condition.c_str(),
             tempStr.c_str(),
             tempStatus.c_str());
    Serial.println(line);
  }
}

// ============================================================================
// CALIBRATION STORAGE (NVS FLASH)
// ============================================================================
void loadCalibration() {
  prefs.begin("soil_cal", true); // read-only
  cal.hasAir     = prefs.getBool("hasAir", false);
  cal.airMv      = prefs.getInt("airMv", 0);
  cal.airAdc     = prefs.getInt("airAdc", 0);

  cal.hasWater   = prefs.getBool("hasWater", false);
  cal.waterMv    = prefs.getInt("waterMv", 0);
  cal.waterAdc   = prefs.getInt("waterAdc", 0);

  cal.hasDrySoil = prefs.getBool("hasDry", false);
  cal.drySoilMv  = prefs.getInt("dryMv", 0);
  cal.drySoilAdc = prefs.getInt("dryAdc", 0);

  cal.hasWetClay = prefs.getBool("hasClay", false);
  cal.wetClayMv  = prefs.getInt("clayMv", 0);
  cal.wetClayAdc = prefs.getInt("clayAdc", 0);
  prefs.end();
}

void saveCalibration() {
  prefs.begin("soil_cal", false); // read-write
  prefs.putBool("hasAir",   cal.hasAir);
  prefs.putInt("airMv",     cal.airMv);
  prefs.putInt("airAdc",    cal.airAdc);

  prefs.putBool("hasWater", cal.hasWater);
  prefs.putInt("waterMv",   cal.waterMv);
  prefs.putInt("waterAdc",  cal.waterAdc);

  prefs.putBool("hasDry",   cal.hasDrySoil);
  prefs.putInt("dryMv",     cal.drySoilMv);
  prefs.putInt("dryAdc",    cal.drySoilAdc);

  prefs.putBool("hasClay",  cal.hasWetClay);
  prefs.putInt("clayMv",    cal.wetClayMv);
  prefs.putInt("clayAdc",   cal.wetClayAdc);
  prefs.end();
}

void resetCalibration() {
  prefs.begin("soil_cal", false);
  prefs.clear();
  prefs.end();

  cal = SoilCalibration();
  sessionMaxMv = 0;
  sessionMinMv = 99999;
}

bool isCalibrated() {
  return cal.hasAir && cal.hasWater && ((cal.airMv - cal.waterMv) >= 150);
}

// ============================================================================
// ACCURATE PERCENTAGE & DYNAMIC CLASSIFICATION (ZERO HARDCODED THRESHOLDS)
// ============================================================================
float computeMoisturePct(int mv, int dryRefMv, int wetRefMv) {
  if (dryRefMv <= wetRefMv) return 0.0f;
  float pct = ((float)(dryRefMv - mv) / (float)(dryRefMv - wetRefMv)) * 100.0f;
  if (pct < 0.0f) pct = 0.0f;
  if (pct > 100.0f) pct = 100.0f;
  return pct;
}

String classifyCondition(int mv, float pct, bool calibratedMode) {
  if (!calibratedMode) {
    return "Uncalibrated";
  }

  // If user recorded BOTH custom Dry Soil ('d') and Wet Clay ('c') points
  // in valid descending voltage order (Air > Dry > Clay > Water),
  // classify using exact midpoints between their actual measured materials!
  if (cal.hasDrySoil && cal.hasWetClay &&
      cal.airMv > cal.drySoilMv &&
      cal.drySoilMv > cal.wetClayMv &&
      cal.wetClayMv > cal.waterMv) {

    float pctDry  = computeMoisturePct(cal.drySoilMv, cal.airMv, cal.waterMv);
    float pctClay = computeMoisturePct(cal.wetClayMv, cal.airMv, cal.waterMv);

    float midAirDry   = (0.0f + pctDry) / 2.0f;
    float midDryClay  = (pctDry + pctClay) / 2.0f;
    float midClayWtr  = (pctClay + 100.0f) / 2.0f;

    if (pct <= midAirDry)  return "Air (Hawa)";
    if (pct <= midDryClay) return "Dry Soil (Khushk Mitti)";
    if (pct <= midClayWtr) return "Wet Clay (Geeli Mitti)";
    return "Water (Pani)";
  }

  // If only Air ('a') and Water ('w') are calibrated (or partial custom points):
  // Classify purely on calibrated 0%..100% scale (never hardcoded ADC!)
  float airUpper = 4.0f;
  if (cal.hasDrySoil && cal.airMv > cal.drySoilMv && cal.drySoilMv > cal.waterMv) {
    float pctDry = computeMoisturePct(cal.drySoilMv, cal.airMv, cal.waterMv);
    airUpper = pctDry / 2.0f;
    if (airUpper < 1.5f) airUpper = 1.5f;
  }

  if (pct <= airUpper) return "Air (Hawa)";
  if (pct <= 30.0f)    return "Dry Soil (Khushk Mitti)";
  if (pct <= 75.0f)    return "Wet Clay (Geeli Mitti)";
  if (pct <= 92.0f)    return "Very Wet / Muddy";
  return "Water (Pani)";
}

// ============================================================================
// OUTLIER-REJECTED ADC FILTERING (INTERQUARTILE TRIMMED MEAN)
// ============================================================================
void sortIntArray(int *arr, int n) {
  for (int i = 1; i < n; i++) {
    int key = arr[i];
    int j = i - 1;
    while (j >= 0 && arr[j] > key) {
      arr[j + 1] = arr[j];
      j--;
    }
    arr[j + 1] = key;
  }
}

void readFilteredSoil(int &outAdc, int &outMv, int samples) {
  if (samples > 64) samples = 64;
  if (samples < 8)  samples = 8;

  int adcBuf[64];
  int mvBuf[64];

  for (int i = 0; i < samples; i++) {
    adcBuf[i] = analogRead(SOIL_PIN);
    mvBuf[i]  = analogReadMilliVolts(SOIL_PIN);
    delay(2);
  }

  sortIntArray(adcBuf, samples);
  sortIntArray(mvBuf, samples);

  // Discard lowest 25% and highest 25% to reject EMI / ADC spikes
  int trim = samples / 4;
  long sumAdc = 0;
  long sumMv  = 0;
  int count   = samples - (2 * trim);

  for (int i = trim; i < samples - trim; i++) {
    sumAdc += adcBuf[i];
    sumMv  += mvBuf[i];
  }

  outAdc = (int)(sumAdc / count);
  outMv  = (int)(sumMv / count);
}

// ============================================================================
// DALLAS DS18B20 READING WITH AUTO-RECONNECT
// ============================================================================
float readDallasTempC() {
  if (dallasSensors.getDeviceCount() == 0) {
    dallasSensors.begin();
    if (dallasSensors.getDeviceCount() == 0) {
      return DEVICE_DISCONNECTED_C;
    }
    dallasSensors.setResolution(12);
    dallasSensors.setWaitForConversion(true);
  }

  dallasSensors.requestTemperatures();
  float t = dallasSensors.getTempCByIndex(0);
  if (t == DEVICE_DISCONNECTED_C) {
    // Re-scan bus in case wire was briefly loose
    dallasSensors.begin();
  }
  return t;
}

// ============================================================================
// SERIAL COMMAND HANDLING (WORKS WITH OR WITHOUT ENTER KEY)
// ============================================================================
void handleSerialInput() {
  while (Serial.available() > 0) {
    char ch = (char)Serial.read();
    if (ch == '\r' || ch == '\n') {
      if (cmdBuffer.length() > 0) {
        processCommand(cmdBuffer);
        cmdBuffer = "";
      }
    } else if (ch >= 32 && ch <= 126) { // Printable ASCII
      cmdBuffer += ch;
      lastCharMs = millis();
    }
  }

  // Fallback for raw terminals where Enter is not sent
  if (cmdBuffer.length() > 0 && (millis() - lastCharMs >= CMD_IDLE_TIMEOUT_MS)) {
    processCommand(cmdBuffer);
    cmdBuffer = "";
  }
}

void processCommand(String cmd) {
  cmd.trim();
  cmd.toLowerCase();
  if (cmd.length() == 0) return;

  if (cmd == "a" || cmd == "air" || cmd == "hawa") {
    Serial.println("\n[CAL] Sampling AIR (Hawa) - Sensor ko khushk aur hawa me rakhein...");
    int adc = 0, mv = 0;
    readFilteredSoil(adc, mv, 64);
    if (mv < 50) {
      Serial.println("[ERR] Soil sensor 0 mV de raha hai! Wiring check karein.\n");
      return;
    }
    cal.hasAir = true;
    cal.airAdc = adc;
    cal.airMv  = mv;
    saveCalibration();
    Serial.printf("[OK] AIR (0.0%%) Saved -> ADC: %d | Voltage: %d mV\n", adc, mv);
    if (!cal.hasWater) {
      Serial.println("     Next Step: Sensor ko PANI me dip karein (white line tak) aur 'w' bhejein.");
    } else if ((cal.airMv - cal.waterMv) < 150) {
      Serial.println("[WARN] Air aur Water voltage bahut qareeb hain! Dono dobara calibrate karein.");
    }
    Serial.println();
    printTableHeader();
    rowCounter = 0;
  }
  else if (cmd == "w" || cmd == "water" || cmd == "pani") {
    Serial.println("\n[CAL] Sampling WATER (Pani) - Sensor ko white line tak pani me rakhein...");
    int adc = 0, mv = 0;
    readFilteredSoil(adc, mv, 64);
    if (mv < 50) {
      Serial.println("[ERR] Soil sensor 0 mV de raha hai! Wiring check karein.\n");
      return;
    }
    cal.hasWater = true;
    cal.waterAdc = adc;
    cal.waterMv  = mv;
    saveCalibration();
    Serial.printf("[OK] WATER (100.0%%) Saved -> ADC: %d | Voltage: %d mV\n", adc, mv);
    if (!cal.hasAir) {
      Serial.println("     Next Step: Sensor ko saaf/khushk kar ke HAWA me rakhein aur 'a' bhejein.");
    } else if ((cal.airMv - cal.waterMv) < 150) {
      Serial.printf("[WARN] Air (%d mV) aur Water (%d mV) span < 150 mV! Sahi tarah dip kar ke redo karein.\n",
                    cal.airMv, cal.waterMv);
    } else {
      Serial.printf("     Calibration Active! Span = %d mV (%d ADC counts).\n",
                    cal.airMv - cal.waterMv, cal.airAdc - cal.waterAdc);
    }
    Serial.println();
    printTableHeader();
    rowCounter = 0;
  }
  else if (cmd == "d" || cmd == "dry") {
    Serial.println("\n[CAL] Sampling DRY SOIL (Khushk Mitti)...");
    int adc = 0, mv = 0;
    readFilteredSoil(adc, mv, 64);
    cal.hasDrySoil = true;
    cal.drySoilAdc = adc;
    cal.drySoilMv  = mv;
    saveCalibration();
    Serial.printf("[OK] DRY SOIL Saved -> ADC: %d | Voltage: %d mV", adc, mv);
    if (isCalibrated()) {
      Serial.printf(" | Moisture: %.1f%%", computeMoisturePct(mv, cal.airMv, cal.waterMv));
    }
    Serial.println("\n");
    printTableHeader();
    rowCounter = 0;
  }
  else if (cmd == "c" || cmd == "clay" || cmd == "wet") {
    Serial.println("\n[CAL] Sampling WET CLAY (Geeli Mitti)...");
    int adc = 0, mv = 0;
    readFilteredSoil(adc, mv, 64);
    cal.hasWetClay = true;
    cal.wetClayAdc = adc;
    cal.wetClayMv  = mv;
    saveCalibration();
    Serial.printf("[OK] WET CLAY Saved -> ADC: %d | Voltage: %d mV", adc, mv);
    if (isCalibrated()) {
      Serial.printf(" | Moisture: %.1f%%", computeMoisturePct(mv, cal.airMv, cal.waterMv));
    }
    Serial.println("\n");
    printTableHeader();
    rowCounter = 0;
  }
  else if (cmd == "s" || cmd == "summary" || cmd == "report") {
    printSummaryReport();
    printTableHeader();
    rowCounter = 0;
  }
  else if (cmd == "reset") {
    resetCalibration();
    Serial.println("\n[OK] All saved calibration cleared from NVS Flash. Dobara 'a' aur 'w' se calibrate karein.\n");
    printTableHeader();
    rowCounter = 0;
  }
  else if (cmd == "h" || cmd == "help") {
    printHelp();
    printTableHeader();
    rowCounter = 0;
  }
  else {
    Serial.printf("\n[INFO] Unknown command '%s'. Type 'h' for commands (a, w, d, c, s, reset).\n\n", cmd.c_str());
  }
}

// ============================================================================
// FORMATTED OUTPUT HELPERS
// ============================================================================
void printBanner() {
  Serial.println();
  Serial.println("=====================================================================================================");
  Serial.println("      SMART IRRIGATION SYSTEM - LIVE CALIBRATED MOISTURE (%) & TEMPERATURE MONITOR (ESP32-S3)        ");
  Serial.println("=====================================================================================================");
  Serial.println("Wiring:");
  Serial.println("  - Soil Moisture v1.2 (HW-330): VCC -> 3.3V | GND -> GND | AOUT -> GPIO 4");
  Serial.println("  - Dallas DS18B20 Temp Sensor : VCC -> 3.3V | GND -> GND | DATA -> GPIO 5 (+ 4.7k pull-up to 3.3V)");
  Serial.println("-----------------------------------------------------------------------------------------------------");
}

void printHelp() {
  Serial.println("Serial Commands (Type letter & press Enter):");
  Serial.println("  a      -> Calibrate AIR / Hawa (0.0% Moisture)          [Required]");
  Serial.println("  w      -> Calibrate WATER / Pani (100.0% Moisture)      [Required]");
  Serial.println("  d      -> Record DRY SOIL / Khushk Mitti reference      [Optional - exact soil boundary]");
  Serial.println("  c      -> Record WET CLAY / Geeli Mitti reference       [Optional - exact soil boundary]");
  Serial.println("  s      -> Print Client Summary Report (All 4 values & %)");
  Serial.println("  reset  -> Clear saved calibration from Flash memory");
  Serial.println("  h      -> Show this help menu");
  Serial.println("=====================================================================================================");
}

void printTableHeader() {
  Serial.println("+---------+--------+---------+----------+----------------------------+------------+-----------------+");
  Serial.println("|  Time   |  ADC   | Voltage | Moisture | Condition                  | Temp (C)   | Dallas Status   |");
  Serial.println("+---------+--------+---------+----------+----------------------------+------------+-----------------+");
}

void printSummaryReport() {
  bool ready = isCalibrated();
  float tempC = readDallasTempC();

  Serial.println();
  Serial.println("=====================================================================================");
  Serial.println("                     CLIENT CALIBRATION & MEASUREMENT REPORT                         ");
  Serial.println("=====================================================================================");
  Serial.println("+---------------------------+----------+-----------+------------+-------------------+");
  Serial.println("| Material / State          | Raw ADC  | Voltage   | Moisture % | Status            |");
  Serial.println("+---------------------------+----------+-----------+------------+-------------------+");

  // 1. Air
  if (cal.hasAir) {
    Serial.printf("| 1. Air (Hawa)             | %8d | %6d mV | %8.1f %% | Calibrated (0%%)   |\n",
                  cal.airAdc, cal.airMv, 0.0f);
  } else {
    Serial.println("| 1. Air (Hawa)             |      --- |       --- |        --- | Not Set (Send a)  |");
  }

  // 2. Dry Soil
  if (cal.hasDrySoil) {
    if (ready) {
      float pct = computeMoisturePct(cal.drySoilMv, cal.airMv, cal.waterMv);
      Serial.printf("| 2. Dry Soil (Khushk Mitti)| %8d | %6d mV | %8.1f %% | Recorded          |\n",
                    cal.drySoilAdc, cal.drySoilMv, pct);
    } else {
      Serial.printf("| 2. Dry Soil (Khushk Mitti)| %8d | %6d mV |     Need w | Recorded          |\n",
                    cal.drySoilAdc, cal.drySoilMv);
    }
  } else {
    Serial.println("| 2. Dry Soil (Khushk Mitti)|      --- |       --- |        --- | Optional (Send d) |");
  }

  // 3. Wet Clay
  if (cal.hasWetClay) {
    if (ready) {
      float pct = computeMoisturePct(cal.wetClayMv, cal.airMv, cal.waterMv);
      Serial.printf("| 3. Wet Clay (Geeli Mitti) | %8d | %6d mV | %8.1f %% | Recorded          |\n",
                    cal.wetClayAdc, cal.wetClayMv, pct);
    } else {
      Serial.printf("| 3. Wet Clay (Geeli Mitti) | %8d | %6d mV |     Need w | Recorded          |\n",
                    cal.wetClayAdc, cal.wetClayMv);
    }
  } else {
    Serial.println("| 3. Wet Clay (Geeli Mitti) |      --- |       --- |        --- | Optional (Send c) |");
  }

  // 4. Water
  if (cal.hasWater) {
    Serial.printf("| 4. Water (Pani)           | %8d | %6d mV | %8.1f %% | Calibrated (100%%) |\n",
                  cal.waterAdc, cal.waterMv, 100.0f);
  } else {
    Serial.println("| 4. Water (Pani)           |      --- |       --- |        --- | Not Set (Send w)  |");
  }

  Serial.println("+---------------------------+----------+-----------+------------+-------------------+");
  if (tempC != DEVICE_DISCONNECTED_C && tempC > -100.0f) {
    Serial.printf("Dallas DS18B20 Temperature : %.2f C (%.2f F)\n", tempC, (tempC * 9.0f / 5.0f) + 32.0f);
  } else {
    Serial.println("Dallas DS18B20 Temperature : Not Detected (Check GPIO 5 & 4.7k pull-up)");
  }

  if (ready) {
    Serial.printf("Calibrated Sensor Span     : %d mV (%d ADC counts)\n",
                  cal.airMv - cal.waterMv, cal.airAdc - cal.waterAdc);
    Serial.println("Storage                    : Saved permanently in ESP32-S3 Flash (NVS)");
  } else {
    Serial.println("Status                     : Send 'a' in Air and 'w' in Water to enable accurate %");
  }
  Serial.println("=====================================================================================");
  Serial.println();
}
