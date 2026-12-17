/*
 * Muon sensor node: VCNL4010 (IR backscatter + ambient light) and
 * MS5803-05BA (pressure + water temperature) on the Qwiic connector.
 *
 * - Takes one reading every READ_EVERY_S (5 min) and averages READS_PER_ROW (3)
 *   of them into a row every 15 min, stamped with the row start time.
 * - Every row is written to flash (RowStore) at once and kept there until the
 *   database confirms it: the ingest API answers each batch with the timestamp
 *   of its last row, and Particle sends that answer back to this device
 *   (webhook response). Unconfirmed rows are sent again at the next attempt.
 * - Sends every SEND_EVERY_S (6 h); after a failure, retries after RETRY_S.
 * - Sleeps (ULTRA_LOW_POWER) between readings with the radio off and connects only
 *   to send, on battery and on external power (VIN, solar, USB-C PD) alike. Stays
 *   awake and online only in bench mode or while a computer has the USB serial port
 *   open (open the serial monitor, then press RESET).
 *
 * - Each row also records the Muon board temperature (TMP112A) and the battery
 *   (charge %, voltage, charging state, power source), taken when the row closes.
 * - CELLULAR_ONLY: connects over cellular with Wi-Fi switched off.
 * - Bench mode (cloud function "bench"): Wi-Fi, stays awake, log lines broadcast over UDP.
 * - Clock: re-synced with the cloud every TIME_SYNC_EVERY_S (1 day), correction logged.
 * - Charger: input limit CHARGER_INPUT_LIMIT_MA (bq24195 default 100 mA), charge current
 *   CHARGE_CURRENT_MA (default 2048 mA), 20 % of it below COLD_CHARGE_BELOW_C.
 *
 * Event "sensors" (format v1, docs/ingest-api-spec.md):
 *   {"v":1,"t0":<ts of first row>,"dt":<row interval s>,["sig":[rsrp_dbm,rsrq_db,access_tech,connect_s],]
 *    "rows":[[ambient,backscatter,pressure_pa,water_temp_c,board_temp_c,battery_pct,battery_state],...]}
 *   Row i is the average of the readings in [t0 + i*dt, t0 + (i+1)*dt). null = no good reading.
 *   battery_state is a System.batteryState() code. "sig" only in the first event of a send.
 *   Up to 1024 bytes (1 data operation). Battery voltage, power source and battery
 *   temperature zone are kept in flash on the board but not sent.
 * Receipt (webhook response to <deviceID>/hook-response/sensors): {"ack":<ts of last row>,...}
 */
#include "Particle.h"
#include "config.h"
#include "MS5803.h"
#include "VCNL4010.h"
#include "RowStore.h"
#include <dirent.h>
#include <mutex>
#include <unistd.h>

SYSTEM_MODE(SEMI_AUTOMATIC);   // we decide when to connect (battery saving)
SYSTEM_THREAD(ENABLED);

SerialLogHandler logHandler(LOG_LEVEL_INFO);

// ---- bench mode -------------------------------------------------------------
// Switched on from the cloud; Wi-Fi + log lines over UDP to the local network.

time_t benchUntil = 0;              // bench mode on until this time (0 = off)
volatile int benchRequest = -1;     // from the cloud function: minutes (0 = off), -1 = none
unsigned long benchRequestAt = 0;

static bool benchActive() { return benchUntil && Time.isValid() && Time.now() < benchUntil; }

// Log handler that collects lines while bench mode is on; loop() broadcasts them.
// (Log handlers may run on any thread and must not send or log themselves.)
class BenchLogHandler : public LogHandler {
public:
    BenchLogHandler() : LogHandler(LOG_LEVEL_INFO) { LogManager::instance()->addHandler(this); }
    void add(const char *line) {
        if (!benchUntil) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (buf_.length() + strlen(line) + 1 > 4096) return;   // full: drop
        buf_ += line;
        buf_ += "\n";
    }
    String take() {
        std::lock_guard<std::mutex> lock(mutex_);
        String out = buf_;
        buf_ = "";
        return out;
    }
protected:
    void logMessage(const char *msg, LogLevel level, const char *category,
                    const LogAttributes &attr) override {
        if (!benchUntil) return;
        char line[300];
        snprintf(line, sizeof(line), "%s [%s] %s: %s", Time.format(TIME_FORMAT_ISO8601_FULL).c_str(),
                 category ? category : "", LogHandler::levelName(level), msg);
        add(line);
    }
private:
    std::mutex mutex_;
    String buf_;
};
BenchLogHandler benchLog;
UDP benchUdp;

// Sends collected log lines as UDP broadcast packets on the Wi-Fi network.
static void sendBenchLog() {
#if Wiring_WiFi
    static bool udpOpen = false;
    if (!benchActive() || !WiFi.ready()) {
        if (udpOpen) { benchUdp.stop(); udpOpen = false; }
        return;
    }
    String text = benchLog.take();
    if (!text.length()) return;
    if (!udpOpen) udpOpen = benchUdp.begin(0);
    IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
    IPAddress bcast(ip[0] | ~mask[0] & 0xFF, ip[1] | ~mask[1] & 0xFF,
                    ip[2] | ~mask[2] & 0xFF, ip[3] | ~mask[3] & 0xFF);
    // Packets of whole lines, up to ~1000 bytes each.
    unsigned start = 0;
    while (start < text.length()) {
        unsigned end = start;
        while (end < text.length()) {
            int nl = text.indexOf('\n', end);
            unsigned next = nl < 0 ? text.length() : (unsigned)nl + 1;
            if (next - start > 1000 && end > start) break;
            end = next;
        }
        benchUdp.sendPacket((const uint8_t *)text.c_str() + start, end - start, bcast, BENCH_LOG_PORT);
        start = end;
    }
#endif
}

// Cloud function "bench": "on", "on <minutes>", "off". Returns minutes left (0 = off).
static int benchCommand(String arg) {
    arg.trim();
    arg.toLowerCase();
    if (arg.startsWith("off")) { benchRequest = 0; benchRequestAt = millis(); return 0; }
    if (!arg.startsWith("on")) return -1;
    int minutes = arg.length() > 2 ? arg.substring(2).trim().toInt() : BENCH_DEFAULT_MIN;
    if (minutes <= 0) minutes = BENCH_DEFAULT_MIN;
    minutes = min(minutes, BENCH_MAX_MIN);
    benchRequest = minutes;
    benchRequestAt = millis();
    return minutes;
}

VCNL4010 vcnl;
MS5803 ms5803(5, 0x76, 4096);   // 5 bar version, address 0x76, max oversampling
RowStore store(STORE_CAP_RECORDS);

bool vcnlOk = false, msOk = false;
// Cloud variables (readable while connected).
double ambientVar = 0, backscatterVar = 0, pressurePaVar = 0, waterTempCVar = 0;
String statusVar;
int pendingVar = 0, storedVar = 0;
String powerVar, networkVar;

// ---- sensors ----------------------------------------------------------------

// Muon power setup, saved on the device:
// - Qwiic power: the Muon powers the Qwiic connector from 3V3_AUX, switched by D7.
// - PMIC_DETECTION: lets Device OS use the Muon's bq24195 charger and MAX17043
//   battery gauge (off on a factory-new M-SoM). Needed for battery readings and
//   for detecting battery power (sleep).
// A changed configuration only takes effect after a reset. Returns true if changed.
static bool setupPower() {
    SystemPowerConfiguration conf = System.getPowerConfiguration();
    bool changed = !conf.isFeatureSet(SystemPowerFeature::PMIC_DETECTION);
    conf.auxiliaryPowerControlPin(D7).interruptPin(A7).feature(SystemPowerFeature::PMIC_DETECTION)
        .powerSourceMaxCurrent(CHARGER_INPUT_LIMIT_MA);   // in case Device OS manages the charger
    System.setPowerConfiguration(conf);
    return changed;
}

static int scanI2C() {
    String found;
    int n = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
        WITH_LOCK(Wire) {
            Wire.beginTransmission(a);
            if (Wire.endTransmission() == 0) { found += String::format("0x%02X ", a); n++; }
        }
    }
    Log.info("I2C devices: %s", n ? found.c_str() : "(none)");
    return n;
}

retained bool powerResetDone = false;

static void initSensors() {
    vcnlOk = vcnl.begin();
    if (vcnlOk) {
        // Same settings as OpenOBS VCNL4010Sensor defaults.
        vcnl.setFrequency(VCNL4010_250);
        vcnl.setLEDcurrent(5);            // 50 mA
        vcnl.setAmbientAveraging(1);      // 2 conversions
        vcnl.setAmbientContinuous(false); // continuous mode hangs alternating reads
    }
    msOk = ms5803.begin();
    statusVar = String::format("vcnl4010=%s ms5803=%s", vcnlOk ? "ok" : "missing", msOk ? "ok" : "missing");
}

// ---- board temperature and battery --------------------------------------------

// Muon on-board TMP112A temperature sensor (I2C 0x48): 12-bit, 0.0625 degC per bit.
static bool readBoardTemp(int16_t &centiC) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(0x48);
        Wire.write(0x00);
        if (Wire.endTransmission(false) != 0) return false;
        if (Wire.requestFrom((uint8_t)0x48, (uint8_t)2) != 2) return false;
        uint8_t hi = Wire.read(), lo = Wire.read();
        int16_t raw = (int16_t)((hi << 8) | lo) >> 4;
        centiC = raw * 25 / 4;
        return true;
    }
    return false;
}

// The Muon's charger (bq24195, I2C 0x6B) and battery gauge (MAX17043, 0x36) are read
// directly: Device OS did not report them on this board, even with PMIC_DETECTION.
static bool i2cRead(uint8_t addr, uint8_t reg, uint8_t *buf, uint8_t n) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(addr);
        Wire.write(reg);
        if (Wire.endTransmission(false) != 0) return false;
        if (Wire.requestFrom(addr, n) != n) return false;
        for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
        return true;
    }
    return false;
}

static bool i2cWrite(uint8_t addr, uint8_t reg, uint8_t value) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(addr);
        Wire.write(reg);
        Wire.write(value);
        return Wire.endTransmission() == 0;
    }
    return false;
}

// bq24195 IINLIM code (REG00 bits 2:0) for CHARGER_INPUT_LIMIT_MA.
static uint8_t inputLimitCode() {
    static const uint16_t ma[] = {100, 150, 500, 900, 1200, 1500, 2000, 3000};
    uint8_t code = 0;
    for (uint8_t i = 0; i < 8; i++) if (ma[i] <= CHARGER_INPUT_LIMIT_MA) code = i;
    return code;
}

// Keeps the charger's settings (checked at every reading, in case the charger resets,
// e.g. after losing all power):
// - input current limit CHARGER_INPUT_LIMIT_MA (factory default 100 mA);
// - charge current CHARGE_CURRENT_MA, cut to 20 % when cold (see config.h);
// - I2C watchdog off: it puts the factory defaults back unless it is fed.
bool coldCharge = true;   // start reduced until the first temperature reading

static void configureCharger() {
    uint8_t r5, r0, r2;
    int16_t centiC;
    if (readBoardTemp(centiC)) {
        float t = centiC / 100.0f;
        bool cold = coldCharge ? t < COLD_CHARGE_BELOW_C + 2.0f : t < COLD_CHARGE_BELOW_C;
        if (cold != coldCharge) Log.info("board %.1f C: %s charge current", t, cold ? "cold, reduced" : "full");
        coldCharge = cold;
    }   // no reading: keep the previous choice
    uint8_t ichg = (uint8_t)((constrain(CHARGE_CURRENT_MA, 512, 4544) - 512) / 64);
    uint8_t want2 = (uint8_t)(ichg << 2) | (coldCharge ? 0x01 : 0x00);   // FORCE_20PCT = bit 0
    if (i2cRead(0x6B, 0x02, &r2, 1) && (r2 & 0xFD) != want2) {           // keep BCOLD (bit 1)
        uint8_t v = (r2 & 0x02) | want2;
        i2cWrite(0x6B, 0x02, v);
        Log.info("charge current set to %u mA%s (REG02 %02X -> %02X)",
                 coldCharge ? CHARGE_CURRENT_MA / 5 : CHARGE_CURRENT_MA, coldCharge ? " (cold)" : "", r2, v);
    }
    if (i2cRead(0x6B, 0x05, &r5, 1) && (r5 & 0x30)) {
        i2cWrite(0x6B, 0x05, r5 & ~0x30);                  // WATCHDOG bits 5:4 = 00: off
        Log.info("charger watchdog turned off (REG05 %02X -> %02X)", r5, r5 & ~0x30);
    }
    if (i2cRead(0x6B, 0x00, &r0, 1) && (r0 & 0x07) != inputLimitCode()) {
        uint8_t v = (r0 & 0xF8) | inputLimitCode();        // keep HIZ and VINDPM bits
        i2cWrite(0x6B, 0x00, v);
        Log.info("charger input limit set to %u mA (REG00 %02X -> %02X)", CHARGER_INPUT_LIMIT_MA, r0, v);
    }
}

struct ChargerStatus {
    bool ok = false;
    uint8_t vbus = 0;      // REG08 VBUS_STAT: 0 no input, 1 USB host, 2 adapter, 3 OTG
    uint8_t chrg = 0;      // REG08 CHRG_STAT: 0 not charging, 1 pre-charge, 2 fast charge, 3 done
    bool powerGood = false;
    uint8_t ntc = 0;       // REG09 NTC_FAULT bits
};

static ChargerStatus readCharger() {
    ChargerStatus c;
    uint8_t r8, r9;
    if (!i2cRead(0x6B, 0x08, &r8, 1)) return c;
    i2cRead(0x6B, 0x09, &r9, 1);              // the first read returns latched faults
    if (!i2cRead(0x6B, 0x09, &r9, 1)) return c;
    c.ok = true;
    c.vbus = r8 >> 6;
    c.chrg = (r8 >> 4) & 0x03;
    c.powerGood = r8 & 0x04;
    c.ntc = r9 & 0x07;
    return c;
}

// Device OS codes, so the database names stay the same.
static uint8_t powerSourceCode(const ChargerStatus &c) {
    if (!c.ok) return POWER_SOURCE_UNKNOWN;
    if (!c.powerGood) return POWER_SOURCE_BATTERY;
    switch (c.vbus) {
        case 1: return POWER_SOURCE_USB_HOST;
        case 2: return POWER_SOURCE_USB_ADAPTER;
        case 3: return POWER_SOURCE_USB_OTG;
        default: return POWER_SOURCE_VIN;
    }
}

static uint8_t batteryStateCode(const ChargerStatus &c) {
    if (!c.ok) return BATTERY_STATE_UNKNOWN;
    if (!c.powerGood) return BATTERY_STATE_DISCHARGING;
    switch (c.chrg) {
        case 1: case 2: return BATTERY_STATE_CHARGING;
        case 3: return BATTERY_STATE_CHARGED;
        default: return BATTERY_STATE_NOT_CHARGING;
    }
}

// MAX17043: VCELL (reg 0x02) in 1.25 mV steps, SOC (reg 0x04) in 1/256 %.
static bool readGauge(float &volts, float &pct) {
    uint8_t b[2];
    if (!i2cRead(0x36, 0x02, b, 2)) return false;
    volts = (((b[0] << 8) | b[1]) >> 4) * 0.00125f;
    if (!i2cRead(0x36, 0x04, b, 2)) return false;
    pct = b[0] + b[1] / 256.0f;
    return true;
}

// Battery temperature zone from the charger (bq24195 REG09 NTC_FAULT bits).
// The Muon wires the battery thermistor only to the charger, so a zone is all
// firmware can get, not a value. The charger powers the thermistor only while
// external power is connected, so on battery alone the zone is unknown.
static uint8_t batteryTempZone(const ChargerStatus &c) {
    if (!c.ok || !c.powerGood) return ZONE_UNKNOWN;
    switch (c.ntc) {
        case 0: return ZONE_NORMAL;
        case 5: return ZONE_COLD;
        case 6: return ZONE_HOT;
        default: return ZONE_UNKNOWN;
    }
}

static void readPowerStatus(Record &r) {
    int16_t t = 0;
    if (readBoardTemp(t)) { r.boardTemp = t; r.flags |= REC_BOARD_TEMP_OK; }
    float pct = -1, volts = 0;
    readGauge(volts, pct);
    if (pct >= 0 && pct <= 110 && volts > 0) {
        r.battPct10 = (uint16_t)lroundf(pct * 10);
        r.battMv = (uint16_t)lroundf(volts * 1000);
        r.flags |= REC_BATTERY_OK;
    }
    ChargerStatus c = readCharger();
    r.battState = batteryStateCode(c);
    r.powerSource = powerSourceCode(c);
    uint8_t zone = batteryTempZone(c);
    r.flags |= zone << REC_BATT_ZONE_SHIFT;
    Log.info("board %.2f C, battery %.1f %% %.3f V, state %d, power source %d, battery temp zone %d",
             t / 100.0, pct, volts, r.battState, r.powerSource, zone);
    uint8_t regs[11];
    if (i2cRead(0x6B, 0x00, regs, 11)) {
        String hex;
        for (int i = 0; i < 11; i++) hex += String::format("%02X ", regs[i]);
        Log.info("charger registers 00-0A: %s", hex.c_str());
    }
}

// ---- rows -------------------------------------------------------------------

struct Accum {
    time_t start = 0;   // 0 = no row open
    int n = 0, nOpt = 0, nPress = 0;
    double ambient = 0, backscatter = 0, pressure = 0, temp = 0;
} acc;

static void finishRow() {
    if (acc.start == 0 || acc.n == 0) { acc = Accum(); return; }
    Record r = {};
    r.ts = (uint32_t)acc.start;
    r.n = acc.n;
    if (acc.nOpt) {
        r.flags |= REC_OPTICAL_OK;
        r.ambient = (uint16_t)lround(acc.ambient / acc.nOpt);
        r.backscatter = (uint16_t)lround(acc.backscatter / acc.nOpt);
    }
    if (acc.nPress) {
        r.flags |= REC_PRESSURE_OK;
        r.pressure = (int32_t)lround(acc.pressure / acc.nPress);
        r.temp = (int16_t)lround(acc.temp / acc.nPress);
    }
    readPowerStatus(r);
    bool ok = store.append(r);
    Log.info("row %s: %lu stored, %lu waiting for the database", Time.format(acc.start, "%H:%M").c_str(),
             (unsigned long)store.total(), (unsigned long)store.pending());
    if (!ok) Log.error("could not write row to flash");
    acc = Accum();
}

static void takeReading(time_t now) {
    configureCharger();
    // Sensors may have lost power in sleep: initialize them before every reading.
    initSensors();
    uint16_t ambient = 0, backscatter = 0;
    if (vcnlOk) {
        ambient = vcnl.readAmbient();
        backscatter = vcnl.readProximity();
    }
    bool opticalOk = vcnlOk && ambient != VCNL4010_READ_FAILED && backscatter != VCNL4010_READ_FAILED;
    bool pressureOk = msOk && ms5803.read();

    time_t rowStart = now - (now % ROW_S);
    if (acc.start && acc.start != rowStart) finishRow();   // missed readings: close the old row
    acc.start = rowStart;
    acc.n++;
    if (opticalOk) { acc.nOpt++; acc.ambient += ambient; acc.backscatter += backscatter; }
    if (pressureOk) {
        acc.nPress++;
        acc.pressure += ms5803.pressureRaw();
        acc.temp += ms5803.temperatureRaw();
    }
    String csv = String::format("%s,%u,%u,%ld,%ld", Time.format(now, TIME_FORMAT_ISO8601_FULL).c_str(),
                                ambient, backscatter, pressureOk ? (long)ms5803.pressureRaw() : 0L,
                                pressureOk ? (long)ms5803.temperatureRaw() : -9999L);
    Serial.println(csv);
    benchLog.add(csv);
    ambientVar = ambient;
    backscatterVar = backscatter;
    pressurePaVar = pressureOk ? ms5803.pressureRaw() : 0;
    waterTempCVar = pressureOk ? ms5803.temperatureRaw() / 100.0 : -99.99;

    if (acc.n >= READS_PER_ROW) finishRow();
}

// ---- sending with database receipts ------------------------------------------

enum SendState { IDLE, CONNECTING, PUBLISH, WAIT_ACK };
SendState sendState = IDLE;
time_t nextSendAt = 0;          // 0 = as soon as the clock is set (send backlog at boot)
unsigned long stateSince = 0, lastPublishMs = 0;
uint32_t batchCount = 0, batchLastTs = 0;
volatile uint32_t gotAck = 0;
volatile bool gotError = false;

static void onHookReply(const char *event, const char *data) {
    if (strstr(event, "hook-error")) {
        Log.warn("database error: %s", data ? data : "");
        gotError = true;
        return;
    }
    const char *p = data ? strstr(data, "\"ack\":") : nullptr;
    if (p) gotAck = strtoul(p + 6, nullptr, 10);
}

// Network report for the first event of a send: [RSRP dBm, RSRQ dB, access technology
// code, seconds to connect]. Empty when not on cellular.
String sigJson;
unsigned connectSeconds = 0;

static String signalJson() {
#if Wiring_Cellular
    if (!Cellular.ready()) return "";
    CellularSignal sig = Cellular.RSSI();
    return String::format("\"sig\":[%d,%d,%d,%u],", (int)lroundf(sig.getStrengthValue()),
                          (int)lroundf(sig.getQualityValue()), (int)sig.getAccessTechnology(),
                          connectSeconds);
#else
    return "";
#endif
}

// Rows are consecutive 15-minute averages: row i is at t0 + i*dt, so rows carry no time.
// A 6 h batch (24 rows) is ~880 bytes: 1 data operation.
static String batchJson(const Record *r, int n) {
    String s = String::format("{\"v\":1,\"t0\":%lu,\"dt\":%d,", n ? (unsigned long)r[0].ts : 0UL, ROW_S);
    s += sigJson;
    s += "\"rows\":[";
    for (int i = 0; i < n; i++) {
        uint8_t f = r[i].flags;
        if (i) s += ",";
        s += (f & REC_OPTICAL_OK) ? String::format("[%u,%u,", r[i].ambient, r[i].backscatter)
                                  : String("[null,null,");
        s += (f & REC_PRESSURE_OK) ? String::format("%ld,%.2f,", (long)r[i].pressure, r[i].temp / 100.0)
                                   : String("null,null,");
        s += (f & REC_BOARD_TEMP_OK) ? String::format("%.1f,", r[i].boardTemp / 100.0) : String("null,");
        s += (f & REC_BATTERY_OK) ? String::format("%.1f,", r[i].battPct10 / 10.0) : String("null,");
        s += String::format("%u]", r[i].battState);
    }
    return s + "]}";
}

// Builds the next batch from the oldest unconfirmed rows: consecutive rows only (a batch
// ends at a gap, e.g. after a power loss), up to the event size limit.
static String nextBatch() {
    Record recs[40];
    int n = store.read(store.acked(), recs, 40);
    for (int i = 1; i < n; i++) {
        if (recs[i].ts != recs[0].ts + (uint32_t)i * ROW_S) { n = i; break; }
    }
    String data;
    size_t maxBytes = min((size_t)MAX_EVENT_BYTES, (size_t)Particle.maxEventDataSize());
    while (n > 0) {
        data = batchJson(recs, n);
        if (data.length() <= maxBytes) break;
        n--;
    }
    batchCount = n;
    batchLastTs = n ? recs[n - 1].ts : 0;
    return data;
}

// Connects to the Particle cloud: over Wi-Fi in bench mode, otherwise over cellular
// only when CELLULAR_ONLY.
static void connectCloud() {
#if Wiring_WiFi
    if (benchActive()) {
#if Wiring_Cellular
        Cellular.off();
#endif
        WiFi.on();
        WiFi.prefer();
        Particle.connect();
        return;
    }
#endif
#if Wiring_Cellular
    if (CELLULAR_ONLY) {
#if Wiring_WiFi
        WiFi.off();
#endif
        Cellular.prefer();
        Cellular.on();
    }
#endif
    Particle.connect();
}

static const char *networkName() {
#if Wiring_Cellular
    if (Cellular.ready()) return "cellular";
#endif
#if Wiring_WiFi
    if (WiFi.ready()) return "wifi";
#endif
    return "none";
}

unsigned long powerCheckedAt = 0;   // 0 = check now (set after every sleep)

static bool onBattery() {
    if (FORCE_BATTERY) return true;
    static bool battery = false;
    unsigned long &last = powerCheckedAt;
    // Checked every loop: read at most every 5 s of awake time, and always after a sleep
    // (millis() barely advances in sleep, so a cached value could outlive a power change).
    if (last == 0 || millis() - last > 5000) {
        last = millis();
        ChargerStatus c = readCharger();
        battery = c.ok && !c.powerGood;          // no external power at the charger input
    }
    return battery;
}

static void radioOff() {
    Particle.disconnect();
    waitFor(Particle.disconnected, 10000);
#if Wiring_WiFi
    WiFi.off();
#endif
#if Wiring_Cellular
    Cellular.off();
    waitFor(Cellular.isOff, 60000);
#endif
}

// Stay awake and online only in bench mode or while a computer has the USB serial port
// open (development). Otherwise sleep between readings and connect only to send, on
// battery and on external power (solar, VIN) alike: this saves the battery and keeps
// cellular data to the sends.
static bool stayAwake() { return benchActive() || Serial.isConnected(); }

static time_t nextBoundary(time_t now, int every) { return (now / every + 1) * every; }

// ---- clock --------------------------------------------------------------------
// Device OS sets the clock when it connects to the cloud. A board that stays connected
// (external power) may not resync for days, so resync explicitly once a day and log the
// correction, which shows how much the clock drifts (1 s resolution).

time_t syncAskedTime = 0;       // board time when the sync was requested (0 = none pending)
unsigned long syncAskedMs = 0;
time_t lastSyncAt = 0;          // board time of our last completed sync (0 = none since boot)

static void maintainTimeSync() {
    if (!Particle.connected() || !Time.isValid()) { syncAskedTime = 0; return; }
    if (syncAskedTime) {
        if (Particle.syncTimePending()) {
            if (millis() - syncAskedMs > 30000) {           // no answer: retry in 10 min
                Log.warn("clock sync: no answer");
                lastSyncAt = Time.now() - TIME_SYNC_EVERY_S + 600;
                syncAskedTime = 0;
            }
            return;
        }
        long expected = (long)syncAskedTime + (long)((millis() - syncAskedMs + 500) / 1000);
        Log.info("clock synced, corrected by %+ld s", (long)Time.now() - expected);
        lastSyncAt = Time.now();
        syncAskedTime = 0;
        return;
    }
    // (Particle.timeSyncedLast() returns a millis() value, not a time: track our own.)
    if (lastSyncAt == 0 || Time.now() - lastSyncAt >= TIME_SYNC_EVERY_S) {
        syncAskedTime = Time.now();
        syncAskedMs = millis();
        Particle.syncTime();
    }
}

static void endSend(bool ok) {
    time_t now = Time.now();
    nextSendAt = ok ? nextBoundary(now, SEND_EVERY_S)
                    : min(now + RETRY_S, nextBoundary(now, SEND_EVERY_S));
    Log.info("send %s; %lu rows waiting; next send %s UTC", ok ? "done" : "FAILED",
             (unsigned long)store.pending(), Time.format(nextSendAt, "%H:%M").c_str());
    sendState = IDLE;
    if (Particle.syncTimePending()) {   // let a daily clock sync finish before going offline
        waitFor(Particle.syncTimeDone, 10000);
        maintainTimeSync();
    }
    if (!stayAwake()) radioOff();
}

static void runSend() {
    switch (sendState) {
    case IDLE:
        if (nextSendAt && Time.now() < nextSendAt) return;
        if (store.pending() == 0) { nextSendAt = nextBoundary(Time.now(), SEND_EVERY_S); return; }
        Log.info("sending %lu rows", (unsigned long)store.pending());
        connectCloud();
        sendState = CONNECTING;
        stateSince = millis();
        break;

    case CONNECTING:
#if Wiring_WiFi && Wiring_Cellular
        // Device OS may bring Wi-Fi up by itself while connecting: keep it off.
        if (CELLULAR_ONLY && !benchActive() && WiFi.isOn()) WiFi.off();
#endif
        if (Particle.connected()) {
            connectSeconds = (millis() - stateSince) / 1000;
            Log.info("connected via %s after %u s", networkName(), connectSeconds);
            sigJson = signalJson();     // sent once, in the first event of this send
            if (sigJson.length()) Log.info("signal %s", sigJson.c_str());
            sendState = PUBLISH;
            stateSince = millis();
        } else if (millis() - stateSince > CONNECT_TIMEOUT_MS) {
            Log.warn("no cloud connection");
            endSend(false);
        }
        break;

    case PUBLISH: {
        if (millis() - lastPublishMs < 1100) return;    // Particle allows ~1 event/s
        if (store.pending() == 0) { endSend(true); return; }
        String data = nextBatch();
        if (batchCount == 0) { endSend(false); return; }
        gotAck = 0;
        gotError = false;
        Particle.publish("sensors", data, PRIVATE | WITH_ACK);
        sigJson = "";
        lastPublishMs = millis();
        stateSince = millis();
        sendState = WAIT_ACK;
        Log.info("sent %lu rows (%u bytes), waiting for receipt", (unsigned long)batchCount, data.length());
        break;
    }

    case WAIT_ACK:
        if (gotAck && gotAck >= batchLastTs) {
            store.setAcked(store.acked() + batchCount);
            Log.info("database confirmed rows up to %s", Time.format(batchLastTs, "%H:%M").c_str());
            sendState = PUBLISH;
        } else if (gotError || millis() - stateSince > ACK_TIMEOUT_MS) {
            if (!gotError) Log.warn("no receipt from the database");
            endSend(false);
        }
        break;
    }
}

// The previous firmware kept events in /usr/pubqueue; remove that leftover.
static void removeOldQueue() {
    DIR *d = opendir("/usr/pubqueue");
    if (!d) return;
    while (struct dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        unlink(String::format("/usr/pubqueue/%s", e->d_name).c_str());
    }
    closedir(d);
    rmdir("/usr/pubqueue");
}

// ---------------------------------------------------------------------------

void setup() {
    bool powerChanged = setupPower();
    Wire.begin();
    delay(100);   // let the sensors power up

    Particle.variable("ambient", ambientVar);
    Particle.variable("backscatter", backscatterVar);
    Particle.variable("pressure_pa", pressurePaVar);
    Particle.variable("water_temp_c", waterTempCVar);
    Particle.variable("status", statusVar);
    Particle.variable("pending", pendingVar);
    Particle.variable("stored", storedVar);
    Particle.variable("power", powerVar);
    Particle.variable("network", networkVar);
    Particle.function("bench", benchCommand);
    // Receipts for this device only (webhook responseTopic/errorResponseTopic).
    Particle.subscribe(System.deviceID() + "/hook-", onHookReply);

    waitFor(Serial.isConnected, 3000);
    if ((scanI2C() == 0 || powerChanged) && !powerResetDone) {
        Log.warn("resetting once to apply the power configuration");
        powerResetDone = true;
        delay(500);
        System.reset();
    }
    powerResetDone = false;
    initSensors();
    Log.info("VCNL4010 %s, MS5803 %s", vcnlOk ? "OK" : "NOT FOUND", msOk ? "OK" : "NOT FOUND");
    configureCharger();
    {
        Record probe = {};
        readPowerStatus(probe);   // logs battery, charger state and raw charger registers
    }

    removeOldQueue();
    if (!store.begin()) Log.error("row store failed to open");

    // Connect at boot: sets the clock and sends any backlog.
    connectCloud();
    Serial.println("time,ambient_light,backscatter,pressure,water_temp");
}

// Applies bench requests from the cloud function and ends bench mode when it times out.
static void handleBench() {
    static bool wasActive = false;
    static unsigned long since = 0;
    int req = benchRequest;
    // Wait 2 s so the function's reply reaches the cloud before the network switches.
    if (req >= 0 && millis() - benchRequestAt > 2000) {
        benchRequest = -1;
        benchUntil = req ? Time.now() + req * 60 : 0;
        if (req) Log.info("bench mode on for %d min: switching to Wi-Fi", req);
    }
    bool active = benchActive();
    if (active && !wasActive) {
        // Switch networks: drop the cellular connection, reconnect over Wi-Fi.
        Particle.disconnect();
        waitFor(Particle.disconnected, 10000);
        connectCloud();
        since = millis();
    } else if (active && !Particle.connected() && millis() - since > BENCH_WIFI_TIMEOUT_MS) {
        Log.warn("bench mode: no Wi-Fi cloud connection (no credentials?), back to cellular");
        benchUntil = 0;
        active = false;
    }
    if (!active && wasActive) {
        if (benchUntil) Log.info("bench mode timed out");
        else Log.info("bench mode off");
        benchUntil = 0;
        Particle.disconnect();
        waitFor(Particle.disconnected, 10000);
#if Wiring_WiFi
        WiFi.off();
#endif
        if (stayAwake()) connectCloud();    // otherwise the sleep logic turns the radio off
    }
    if (active && Particle.connected()) since = millis();
    wasActive = active;
}

void loop() {
    static time_t nextReadAt = 0;
    static unsigned long lastConnectTry = 0;

    pendingVar = store.pending();
    storedVar = store.total();
    powerVar = onBattery() ? "battery" : "external";
    networkVar = networkName();

    if (!Time.isValid()) {
        // No clock yet (first boot): keep trying to reach the cloud.
        if (millis() - lastConnectTry > 60000) { lastConnectTry = millis(); connectCloud(); }
        return;
    }
    time_t now = Time.now();

    if (nextReadAt == 0) nextReadAt = nextBoundary(now, READ_EVERY_S);
    if (now >= nextReadAt) {
        takeReading(now);
        nextReadAt = nextBoundary(now, READ_EVERY_S);
    }

    maintainTimeSync();
    runSend();
    handleBench();
    sendBenchLog();

    if (stayAwake()) {
        // Bench mode or USB serial open: stay online.
        if (!Particle.connected() && millis() - lastConnectTry > 60000) {
            lastConnectTry = millis();
            connectCloud();
        }
        return;
    }

    // Sleep until the next reading or send, with the radio off (any power source).
    if (sendState != IDLE) return;
    time_t wake = nextReadAt;
    if (nextSendAt && nextSendAt < wake && store.pending()) wake = nextSendAt;
    long secs = (long)(wake - Time.now());
    if (secs < 3) return;
    if (Particle.connected() || Network.isOn()) radioOff();
    Log.info("sleeping %ld s", secs);
    SystemSleepConfiguration conf;
    conf.mode(SystemSleepMode::ULTRA_LOW_POWER).duration(std::chrono::seconds(secs));
    System.sleep(conf);
    powerCheckedAt = 0;   // re-read the power source after waking
}
