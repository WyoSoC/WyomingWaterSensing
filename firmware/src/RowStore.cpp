#include "RowStore.h"
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define DIR_PATH   "/usr/muon"
#define ROWS_PATH  "/usr/muon/rows2.bin"
#define ROWS_TMP   "/usr/muon/rows2.tmp"
#define ACKED_PATH "/usr/muon/acked2"
#define ACKED_TMP  "/usr/muon/acked2.tmp"
// Format 1 (16-byte rows, no battery data), converted once at boot.
#define V1_ROWS    "/usr/muon/rows.bin"
#define V1_ACKED   "/usr/muon/acked"

struct __attribute__((packed)) RecordV1 {
    uint32_t ts; uint16_t ambient, backscatter; int32_t pressure; int16_t temp; uint8_t n, flags;
};

static Logger storeLog("app.store");

bool RowStore::begin() {
    mkdir(DIR_PATH, 0777);

    struct stat st;
    uint32_t bytes = (stat(ROWS_PATH, &st) == 0) ? (uint32_t)st.st_size : 0;
    nTotal = bytes / sizeof(Record);

    nAcked = 0;
    int fd = open(ACKED_PATH, O_RDONLY);
    if (fd >= 0) {
        uint32_t v;
        if (::read(fd, &v, sizeof(v)) == sizeof(v)) nAcked = v;
        close(fd);
    }
    if (nAcked > nTotal) nAcked = nTotal;

    // A power loss in the middle of an append can leave a partial record: drop it.
    if (bytes % sizeof(Record)) {
        storeLog.warn("dropping partial record (%lu bytes)", (unsigned long)(bytes % sizeof(Record)));
        if (!keepFrom(0, nTotal)) return false;
    }
    migrateV1();
    storeLog.info("%lu rows stored, %lu confirmed, %lu waiting",
             (unsigned long)nTotal, (unsigned long)nAcked, (unsigned long)pending());
    return true;
}

bool RowStore::append(const Record &r) {
    if (nTotal >= cap) {
        // Full: drop the oldest quarter, confirmed rows first.
        uint32_t drop = cap / 4;
        if (drop > nAcked) storeLog.error("store full: dropping %lu unconfirmed rows",
                                     (unsigned long)(drop - nAcked));
        if (!keepFrom(drop, nTotal - drop)) return false;
        nAcked = (nAcked > drop) ? nAcked - drop : 0;
        saveAcked();
    }
    int fd = open(ROWS_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return false;
    bool ok = write(fd, &r, sizeof(r)) == (int)sizeof(r);
    close(fd);   // close commits the write to flash
    if (ok) nTotal++;
    return ok;
}

int RowStore::read(uint32_t index, Record *out, int max) {
    if (index >= nTotal || max <= 0) return 0;
    uint32_t n = nTotal - index;
    if (n > (uint32_t)max) n = max;
    int fd = open(ROWS_PATH, O_RDONLY);
    if (fd < 0) return 0;
    int got = 0;
    if (lseek(fd, index * sizeof(Record), SEEK_SET) >= 0) {
        int bytes = ::read(fd, out, n * sizeof(Record));
        if (bytes > 0) got = bytes / sizeof(Record);
    }
    close(fd);
    return got;
}

bool RowStore::setAcked(uint32_t count) {
    nAcked = count > nTotal ? nTotal : count;
    return saveAcked();
}

bool RowStore::saveAcked() {
    // Write a new file and rename it over the old one, so a power loss
    // leaves either the old or the new count, never a broken one.
    int fd = open(ACKED_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    bool ok = write(fd, &nAcked, sizeof(nAcked)) == (int)sizeof(nAcked);
    close(fd);
    return ok && rename(ACKED_TMP, ACKED_PATH) == 0;
}

bool RowStore::keepFrom(uint32_t first, uint32_t count) {
    int in = open(ROWS_PATH, O_RDONLY);
    int out = open(ROWS_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (in < 0 || out < 0) {
        if (in >= 0) close(in);
        if (out >= 0) close(out);
        return false;
    }
    bool ok = lseek(in, first * sizeof(Record), SEEK_SET) >= 0;
    Record buf[32];
    uint32_t left = count;
    while (ok && left) {
        uint32_t n = left < 32 ? left : 32;
        int want = n * sizeof(Record);
        ok = ::read(in, buf, want) == want && write(out, buf, want) == want;
        left -= n;
    }
    close(in);
    close(out);
    if (!ok || rename(ROWS_TMP, ROWS_PATH) != 0) return false;
    nTotal = count;
    return true;
}

void RowStore::migrateV1() {
    struct stat st;
    if (stat(V1_ROWS, &st) != 0) return;
    uint32_t total = st.st_size / sizeof(RecordV1), acked = 0;
    int fd = open(V1_ACKED, O_RDONLY);
    if (fd >= 0) {
        if (::read(fd, &acked, sizeof(acked)) != sizeof(acked)) acked = 0;
        close(fd);
    }
    if (acked > total) acked = total;
    // Only unconfirmed rows need to move; confirmed ones are already in the database.
    uint32_t moved = 0;
    fd = open(V1_ROWS, O_RDONLY);
    if (fd >= 0 && lseek(fd, acked * sizeof(RecordV1), SEEK_SET) >= 0) {
        RecordV1 v;
        while (::read(fd, &v, sizeof(v)) == sizeof(v)) {
            Record r = {};
            r.ts = v.ts; r.ambient = v.ambient; r.backscatter = v.backscatter;
            r.pressure = v.pressure; r.temp = v.temp; r.n = v.n; r.flags = v.flags;
            if (append(r)) moved++;
        }
    }
    if (fd >= 0) close(fd);
    storeLog.info("converted %lu unconfirmed rows from format 1", (unsigned long)moved);
    unlink(V1_ROWS);
    unlink(V1_ACKED);
}
