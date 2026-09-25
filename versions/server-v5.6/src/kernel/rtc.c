// SmolOS - CMOS RTC driver. Reads wall-clock time + date from the
// motherboard real-time clock at I/O ports 0x70/0x71.

#include "kernel.h"
#include "io.h"

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

static uint8_t cmos_read(uint8_t reg) {
    // Bit 7 of the index port is the NMI-disable latch; keep it clear so
    // NMIs stay enabled (the old `reg | 0x80` masked NMIs for the whole
    // uptime after the first read).
    outb(CMOS_ADDR, reg & 0x7F);
    return inb(CMOS_DATA);
}

static int update_in_progress(void) {
    return cmos_read(0x0A) & 0x80;
}

static uint8_t bcd_to_bin(uint8_t v) {
    return ((v >> 4) * 10) + (v & 0x0F);
}

static void read_raw(uint8_t *v) {
    v[0] = cmos_read(0x00); v[1] = cmos_read(0x02); v[2] = cmos_read(0x04);
    v[3] = cmos_read(0x07); v[4] = cmos_read(0x08); v[5] = cmos_read(0x09);
    v[6] = cmos_read(0x32);
}

void rtc_read(rtc_time_t *t) {
    // Bounded UIP wait: a board with no RTC reads 0xFF here forever, and
    // this runs once a second from the WM loop.
    for (int spin = 0; spin < 200000 && update_in_progress(); spin++) { }

    // Read the register set twice until both passes agree, so an update
    // that starts between the UIP check and the reads can't tear the
    // time (12:59:59 -> 13:59:59).
    uint8_t a[7], b[7];
    read_raw(a);
    for (int tries = 0; tries < 4; tries++) {
        read_raw(b);
        if (memcmp(a, b, sizeof(a)) == 0) break;
        memcpy(a, b, sizeof(a));
    }
    uint8_t sec  = a[0];
    uint8_t min  = a[1];
    uint8_t hour = a[2];
    uint8_t day  = a[3];
    uint8_t mon  = a[4];
    uint8_t yr   = a[5];
    uint8_t cent = a[6];                  // ACPI century register; may be junk

    uint8_t status_b = cmos_read(0x0B);
    int bcd = !(status_b & 0x04);
    int h12 = !(status_b & 0x02);

    if (bcd) {
        sec  = bcd_to_bin(sec);
        min  = bcd_to_bin(min);
        hour = bcd_to_bin(hour & 0x7F) | (hour & 0x80);
        day  = bcd_to_bin(day);
        mon  = bcd_to_bin(mon);
        yr   = bcd_to_bin(yr);
        if (cent) cent = bcd_to_bin(cent);
    }

    if (h12) {
        // 12-hour mode: bit 7 = PM. 12 AM is 0h, 12 PM is 12h.
        int h  = hour & 0x7F;
        int pm = hour & 0x80;
        if (h == 12) h = 0;
        if (pm) h += 12;
        hour = (uint8_t)h;
    }
    hour &= 0x7F;

    // Some BIOSes don't expose the ACPI century register at all and
    // CMOS register 0x32 reads back garbage (0xFF, 0x00, etc.). Sanity-
    // check the value and otherwise pin the century to 2000s. Without
    // this guard a junk century like 0x12 made `year` jump to ~1212.
    int year;
    if (cent >= 19 && cent <= 21) year = cent * 100 + yr;
    else                          year = 2000 + yr;        // assume 21st century

    // RTC year-of-century is 0..99; clamp so a corrupt CMOS read can't
    // produce a wildly out-of-range year.
    if (yr > 99) year = 2000 + (yr % 100);

    // Clamp everything to a sane range so a dead CMOS (0x00 / 0xFF reads)
    // can't feed out-of-range indices to the calendar apps.
    if (sec  > 59) sec = 59;
    if (min  > 59) min = 59;
    if (hour > 23) hour = 23;
    if (mon < 1 || mon > 12) mon = 1;
    if (day < 1 || day > 31) day = 1;
    t->second = sec;
    t->minute = min;
    t->hour   = hour;
    t->day    = day;
    t->month  = mon;
    t->year   = year;
}

// Days since 1970-01-01 for a (year, month, day) tuple in Gregorian.
static uint64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint64_t)era * 146097 + (int64_t)doe - 719468;
}

uint64_t rtc_unix(const rtc_time_t *t) {
    uint64_t days = days_from_civil(t->year, t->month, t->day);
    return days * 86400ULL + (uint64_t)t->hour * 3600 +
           (uint64_t)t->minute * 60 + t->second;
}

void rtc_init(void) {
    rtc_time_t t;
    rtc_read(&t);
    kprintf("[rtc] %04d-%02d-%02d %02d:%02d:%02d\n",
            t.year, t.month, t.day, t.hour, t.minute, t.second);
}

// v5.0: set the CMOS clock from unix seconds (UTC). Used by the NTP
// client. Writes in the format the RTC is running (BCD/binary, 24 h).
static uint8_t bin_to_bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static void cmos_write(uint8_t reg, uint8_t v) { outb(CMOS_ADDR, reg & 0x7F); outb(CMOS_DATA, v); }
void rtc_set_unix(uint64_t unix_secs) {
    // civil from days (Howard Hinnant)
    int64_t days = (int64_t)(unix_secs / 86400);
    uint32_t rem = (uint32_t)(unix_secs % 86400);
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint64_t mp = (5 * doy + 2) / 153;
    uint32_t d = (uint32_t)(doy - (153 * mp + 2) / 5 + 1);
    uint32_t m = (uint32_t)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2) y++;
    uint8_t sec = (uint8_t)(rem % 60), min = (uint8_t)(rem / 60 % 60), hour = (uint8_t)(rem / 3600);
    uint8_t status_b = cmos_read(0x0B);
    int bcd = !(status_b & 0x04);
    cmos_write(0x0B, status_b | 0x80);                       // SET: halt updates
    cmos_write(0x00, bcd ? bin_to_bcd(sec) : sec);
    cmos_write(0x02, bcd ? bin_to_bcd(min) : min);
    cmos_write(0x04, bcd ? bin_to_bcd(hour) : hour);          // 24 h (bit 1 of status B forced below)
    cmos_write(0x07, bcd ? bin_to_bcd((uint8_t)d) : (uint8_t)d);
    cmos_write(0x08, bcd ? bin_to_bcd((uint8_t)m) : (uint8_t)m);
    cmos_write(0x09, bcd ? bin_to_bcd((uint8_t)(y % 100)) : (uint8_t)(y % 100));
    cmos_write(0x32, bcd ? bin_to_bcd((uint8_t)(y / 100)) : (uint8_t)(y / 100));
    cmos_write(0x0B, (uint8_t)((status_b & ~0x80) | 0x02));  // run again, 24-hour mode
}
