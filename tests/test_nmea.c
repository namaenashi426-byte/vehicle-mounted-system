#include "test_common.h"
#include "services/nmea.h"
#include <math.h>
#include <string.h>

/* 每条样本实际重算校验和，避免“坏方向”被坏校验提前拦住，造成假覆盖。 */
static int parse_body(const char *body, GpsFix *fix)
{
    unsigned int sum = 0;
    for (const char *p = body; *p; ++p) sum ^= (unsigned char)*p;
    char sentence[256];
    snprintf(sentence, sizeof(sentence), "$%s*%02X", body, sum);
    return nmea_parse_gga(sentence, fix);
}

static void rejected(const char *body)
{
    GpsFix fix;
    memset(&fix, 0x7f, sizeof(fix));
    CHECK(parse_body(body, &fix) == -1);
    CHECK(fix.valid == 0 && fix.utc_time == 0 && fix.utc_millisecond == 0);
    CHECK(fix.lat == 0 && fix.lon == 0 && fix.fix_quality == 0 && fix.satellites == 0);
}

static int parse_rmc_body(const char *body, GpsRmc *rmc)
{
    unsigned int sum = 0;
    for (const char *p = body; *p; ++p) sum ^= (unsigned char)*p;
    char sentence[256];
    snprintf(sentence, sizeof(sentence), "$%s*%02X", body, sum);
    return nmea_parse_rmc(sentence, rmc);
}

static void rejected_rmc(const char *body)
{
    GpsRmc rmc;
    memset(&rmc, 0x7f, sizeof(rmc));
    CHECK(parse_rmc_body(body, &rmc) == -1);
    CHECK(rmc.valid == 0 && rmc.utc_time == 0 && rmc.lat == 0 && rmc.lon == 0);
}

int main(void)
{
    GpsFix fix;
    CHECK(parse_body("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,", &fix) == 0);
    CHECK(fix.valid == 1 && fix.utc_time == 123519 && fix.utc_millisecond == 0);
    CHECK(fabs(fix.lat - 48.1173) < 0.000001 && fabs(fix.lon - 11.5166667) < 0.000001);
    CHECK(parse_body("GPGGA,123519.00,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,", &fix) == 0);
    CHECK(fix.utc_time == 123519 && fix.utc_millisecond == 0);
    CHECK(parse_body("GNGGA,000001.5,4807.038,S,01131.000,W,1,08,0.9,0,M,0,M,,", &fix) == 0);
    CHECK(fix.utc_time == 1 && fix.utc_millisecond == 500 && fix.lat < 0 && fix.lon < 0);
    CHECK(parse_body("GPGGA,235960.1234,4807.038,N,01131.000,E,1,08,0.9,0,M,0,M,,", &fix) == 0);
    CHECK(fix.utc_time == 235960 && fix.utc_millisecond == 123);
    CHECK(parse_body("GPGGA,,,,,,0,00,99.99,,,,,,", &fix) == 0);
    CHECK(fix.valid == 0 && fix.fix_quality == 0 && fix.satellites == 0);
    rejected("GPGGA,123519.,4807.038,N,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,246100.0,4807.038,N,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,12351,4807.038,N,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,123519,4807.038,X,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,123519,9907.038,N,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,123519,nan,N,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,123519,1e100,N,01131.000,E,1,08,0.9,0,M,0,M,,");
    rejected("GPGGA,123519,4807.038,N,01131.000,E,4294967297,08,0.9,0,M,0,M,,");
    rejected("GPGGA,123519,,,,,1,08,0.9,0,M,0,M,,");
    CHECK(nmea_parse_gga("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*00", &fix) == -1);
    CHECK(nmea_parse_gga(NULL, &fix) == -1 && fix.valid == 0);
    CHECK(nmea_parse_gga("", NULL) == -1);

    GpsRmc rmc;
    CHECK(parse_rmc_body("GPRMC,123519.50,A,4807.038,N,01131.000,E,022.4,084.4,230326,003.1,W", &rmc) == 0);
    CHECK(rmc.valid == 1 && rmc.utc_time == 123519 && rmc.utc_millisecond == 500);
    CHECK(rmc.year == 2026 && rmc.month == 3 && rmc.day == 23);
    CHECK(fabs(rmc.speed_knots - 22.4) < 0.000001);
    CHECK(fabs(rmc.course_deg - 84.4) < 0.000001);
    CHECK(parse_rmc_body("GPRMC,123519,A,4807.038,S,01131.000,W,0,0,230326,,", &rmc) == 0);
    CHECK(rmc.lat < 0 && rmc.lon < 0);
    CHECK(parse_rmc_body("GPRMC,123519,V,,,,,,,230326,,", &rmc) == 0);
    CHECK(rmc.valid == 0);
    rejected_rmc("GPRMC,123519,A,4807.038,N,01131.000,E,bad,20,230326,,");
    rejected_rmc("GPRMC,123519,A,4807.038,N,01131.000,E,10,20,320326,,");
    rejected_rmc("GPRMC,123519,A,4807.038,N,01131.000,E,10,20,230326,,*00");
    CHECK(nmea_parse_rmc(NULL, &rmc) == -1 && rmc.valid == 0);

    printf("PASS nmea: %d checks\n", checks);
    return 0;
}
