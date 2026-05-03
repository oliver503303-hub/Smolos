// SmolOS - CMOS RTC driver. Reads wall-clock time + date from the
// motherboard real-time clock at I/O ports 0x70/0x71.

#include "kernel.h"
#include "io.h"

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_ADDR, reg | 0x80);          // bit 7 set = NMI disable while reading
    return inb(CMOS_DATA);
}

static int update_in_progress(void) {
    return cmos_read(0x0A) & 0x80;
}

static uint8_t bcd_to_bin(uint8_t v) {
    return ((v >> 4) * 10) + (v & 0x0F);
}

void rtc_read(rtc_time_t *t) {
    while (update_in_progress()) { }

    uint8_t sec  = cmos_read(0x00);
    uint8_t min  = cmos_read(0x02);
    uint8_t hour = cmos_read(0x04);
    uint8_t day  = cmos_read(0x07);
    uint8_t mon  = cmos_read(0x08);
    uint8_t yr   = cmos_read(0x09);
    uint8_t cent = cmos_read(0x32);       // ACPI century register; may be junk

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

    if (h12 && (hour & 0x80)) {
        hour = ((hour & 0x7F) + 12) % 24;
    }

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
