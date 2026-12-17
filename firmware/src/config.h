/* Timing for the sensor node. Set TEST_MODE to 1 for a quick bench test:
 * short intervals, and battery behavior (sleep, radio off) even on USB. */
#pragma once

#define TEST_MODE 0

#if TEST_MODE
const int READ_EVERY_S = 20;          // one reading every 20 s
const int READS_PER_ROW = 3;          // row every 60 s
const int SEND_EVERY_S = 3 * 60;      // send every 3 min
const int RETRY_S = 60;               // after a failed send
const bool FORCE_BATTERY = true;
#else
const int READ_EVERY_S = 5 * 60;      // one reading every 5 min
const int READS_PER_ROW = 3;          // averaged into a row every 15 min
const int SEND_EVERY_S = 6 * 3600;    // send at 00, 06, 12, 18 UTC
const int RETRY_S = 30 * 60;          // after a failed send
const bool FORCE_BATTERY = false;
#endif

const int ROW_S = READ_EVERY_S * READS_PER_ROW;
// Send over cellular only: Wi-Fi is switched off. false = use whatever network works.
const bool CELLULAR_ONLY = true;
// Bench mode, switched from the cloud: particle call <device> bench "on [minutes]" / "off".
// While on: Wi-Fi instead of cellular, stays awake, log lines are broadcast over UDP to the
// local network (tools/benchlog.py on a computer prints them). Switches itself off.
const int BENCH_DEFAULT_MIN = 60;
const int BENCH_MAX_MIN = 480;
const uint16_t BENCH_LOG_PORT = 5140;
const unsigned long BENCH_WIFI_TIMEOUT_MS = 2 * 60 * 1000;   // no Wi-Fi cloud connection: give up
// Clock: re-sync with the Particle cloud at least this often (also while always connected).
const int TIME_SYNC_EVERY_S = 24 * 3600;
// Charger input current limit (bq24195 IINLIM): matches the 5 V 500 mA solar panel.
// Allowed: 100, 150, 500, 900, 1200, 1500, 2000, 3000 mA.
const uint16_t CHARGER_INPUT_LIMIT_MA = 500;
// Battery: 3100 mAh 18650 Li-ion (11.47 Wh) with 10K NTC on the 3-pin connector.
// Charge current (bq24195 ICHG, 512-4544 mA in 64 mA steps): ~0.5C. Factory default is 2048 mA.
const uint16_t CHARGE_CURRENT_MA = 1536;
// Cold: the charger itself stops charging below ~0 C (battery NTC). Between 0 and ~10 C
// Li-ion cells need a lower current: below COLD_CHARGE_BELOW_C (board temperature, as a
// stand-in for the battery) charge at 20 % of CHARGE_CURRENT_MA (~0.1C); back to full
// current above COLD_CHARGE_BELOW_C + 2.
const float COLD_CHARGE_BELOW_C = 10.0;
const unsigned MAX_EVENT_BYTES = 1024;            // 1 Particle data operation per event (capped at Particle.maxEventDataSize())
const unsigned long CONNECT_TIMEOUT_MS = 5 * 60 * 1000;
const unsigned long ACK_TIMEOUT_MS = 30 * 1000;   // wait for the database receipt
const uint32_t STORE_CAP_RECORDS = 43690;         // 1 MB of flash (24-byte rows): ~15 months
