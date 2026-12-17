/* RowStore: sensor rows kept in flash until the database confirms them.
 *
 * Rows are fixed 24-byte records appended to /usr/muon/rows2.bin. A second
 * file holds how many records (from the start) the database has confirmed.
 * Confirmed rows stay as a local archive until the store reaches its cap;
 * then the oldest rows are dropped, confirmed ones first.
 */
#pragma once
#include "Particle.h"

struct __attribute__((packed)) Record {
    uint32_t ts;           // row start, Unix seconds UTC
    uint16_t ambient;      // raw counts (average)
    uint16_t backscatter;  // raw counts (average)
    int32_t pressure;      // Pa (= 0.01 mbar)
    int16_t temp;          // water temperature, 0.01 degC
    uint8_t n;             // readings taken in the row
    uint8_t flags;         // REC_* bits: which values are valid
    int16_t boardTemp;     // Muon board temperature (TMP112A), 0.01 degC
    uint16_t battMv;       // battery voltage, mV
    uint16_t battPct10;    // battery charge, 0.1 %
    uint8_t battState;     // System.batteryState() value
    uint8_t powerSource;   // System.powerSource() value
};
static_assert(sizeof(Record) == 24, "Record must be 24 bytes");

const uint8_t REC_OPTICAL_OK = 0x01;
const uint8_t REC_PRESSURE_OK = 0x02;
const uint8_t REC_BOARD_TEMP_OK = 0x04;
const uint8_t REC_BATTERY_OK = 0x08;   // battery charge and voltage
// Bits 4-5: battery temperature zone from the charger's thermistor input.
const uint8_t REC_BATT_ZONE_SHIFT = 4;
enum BattTempZone : uint8_t { ZONE_UNKNOWN = 0, ZONE_NORMAL = 1, ZONE_COLD = 2, ZONE_HOT = 3 };

class RowStore {
public:
    explicit RowStore(uint32_t capRecords) : cap(capRecords) {}

    bool begin();                                     // open/repair the store
    bool append(const Record &r);
    int read(uint32_t index, Record *out, int max);   // returns records read
    bool setAcked(uint32_t count);                    // records confirmed from the start

    uint32_t total() const { return nTotal; }
    uint32_t acked() const { return nAcked; }
    uint32_t pending() const { return nTotal - nAcked; }

private:
    bool keepFrom(uint32_t first, uint32_t count);    // rewrite file with a range only
    bool saveAcked();
    void migrateV1();                                 // convert rows left by the 16-byte format

    uint32_t cap;
    uint32_t nTotal = 0, nAcked = 0;
};
