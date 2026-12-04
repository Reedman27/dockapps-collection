/* Unit tests for the battery logic: thresholds, parsing, combining several
 * batteries, and scanning fake /sys/class/power_supply trees.
 * Build and run: see `make unit`. */
#define main wmbat_main
#include "../wmbat.c"
#undef main

#include <sys/stat.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* ---- fake sysfs ---- */
static char root[256];

static void put(const char *supply, const char *file, const char *text)
{
    char path[600];
    snprintf(path, sizeof path, "%s/%s", root, supply);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/%s/%s", root, supply, file);
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static void fresh(void)
{
    char cmd[300];
    if (root[0]) { snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); if (system(cmd)) exit(2); }
    snprintf(root, sizeof root, "/tmp/wmbat-test-XXXXXX");
    if (!mkdtemp(root)) { perror("mkdtemp"); exit(2); }
}

static Reading scan_now(void)
{
    Reading r;
    scan(root, &r);
    return r;
}

static Battery energy_bat(long long now, long long full, ChargeState st)
{
    Battery b = { now, full, -1, -1, -1, st };
    return b;
}

int main(void)
{
    /* ---- thresholds: the exact boundaries from the specification ---- */
    CHECK(level_for(100) == LV_TEAL);
    CHECK(level_for(40) == LV_TEAL);
    CHECK(level_for(39) == LV_AMBER);
    CHECK(level_for(20) == LV_AMBER);
    CHECK(level_for(19) == LV_RED);
    CHECK(level_for(0) == LV_RED);
    for (int p = 0; p <= 100; p++) {                /* every value, against an independent statement of the table */
        Level want = p >= 40 ? LV_TEAL : (p >= 20 && p <= 39) ? LV_AMBER : LV_RED;
        CHECK(level_for(p) == want);
    }
    CHECK(level_bright(LV_TEAL) == C_TEAL && level_bright(LV_AMBER) == C_AMBER && level_bright(LV_RED) == C_RED);
    CHECK(level_dim(LV_TEAL) == C_TDIM && level_dim(LV_AMBER) == C_ADIM && level_dim(LV_RED) == C_RDIM);

    /* ---- number and state parsing ---- */
    CHECK(parse_number("0") == 0);
    CHECK(parse_number("12345") == 12345);
    CHECK(parse_number("") == -1);
    CHECK(parse_number("12a") == -1);
    CHECK(parse_number("-5") == -1);
    CHECK(parse_number(" 5") == -1);
    CHECK(parse_number("1000000000000") == 1000000000000LL);
    CHECK(parse_number("1000000000001") == -1);                 /* too big to be real */
    CHECK(parse_number("99999999999999999999999999") == -1);    /* would overflow */
    CHECK(parse_state("Charging") == CS_CHARGING);
    CHECK(parse_state("Discharging") == CS_DISCHARGING);
    CHECK(parse_state("Full") == CS_FULL);
    CHECK(parse_state("Not charging") == CS_NOTCHARGING);
    CHECK(parse_state("charging") == CS_CHARGING);
    CHECK(parse_state("Unknown") == CS_UNKNOWN);
    CHECK(parse_state("") == CS_UNKNOWN);
    CHECK(parse_state("Charging!") == CS_UNKNOWN);

    /* ---- combine: one battery ---- */
    Reading r;
    Battery b1[1];
    b1[0] = energy_bat(50, 100, CS_DISCHARGING); memset(&r, 0, sizeof r); combine(b1, 1, &r);
    CHECK(r.avail == AV_OK && r.pct == 50 && r.state == CS_DISCHARGING && r.nbat == 1);
    b1[0] = energy_bat(399, 1000, CS_UNKNOWN); combine(b1, 1, &r); CHECK(r.pct == 40);     /* 39.9 -> 40, teal */
    b1[0] = energy_bat(394, 1000, CS_UNKNOWN); combine(b1, 1, &r); CHECK(r.pct == 39);     /* 39.4 -> 39, amber */
    b1[0] = energy_bat(395, 1000, CS_UNKNOWN); combine(b1, 1, &r); CHECK(r.pct == 40);     /* 39.5 rounds up */
    b1[0] = energy_bat(1000, 1000, CS_FULL); combine(b1, 1, &r); CHECK(r.pct == 100 && r.state == CS_FULL);
    b1[0] = energy_bat(0, 1000, CS_DISCHARGING); combine(b1, 1, &r); CHECK(r.pct == 0);
    b1[0] = energy_bat(1200, 1000, CS_FULL); combine(b1, 1, &r); CHECK(r.pct == 100);     /* more than full: clamped */
    b1[0] = energy_bat(5, 0, CS_UNKNOWN); b1[0].capacity = 33; combine(b1, 1, &r);        /* energy_full 0: use capacity */
    CHECK(r.avail == AV_OK && r.pct == 33);
    { Battery c = { -1, -1, 3000, 4000, -1, CS_CHARGING }; combine(&c, 1, &r); CHECK(r.pct == 75 && r.state == CS_CHARGING); }
    { Battery c = { -1, -1, -1, -1, 64, CS_UNKNOWN }; combine(&c, 1, &r); CHECK(r.pct == 64 && r.state == CS_UNKNOWN); }
    { Battery c = { -1, -1, -1, -1, -1, CS_UNKNOWN }; combine(&c, 1, &r); CHECK(r.avail == AV_NODATA); }

    /* ---- combine: several batteries ---- */
    Battery two[2];
    two[0] = energy_bat(10, 100, CS_DISCHARGING);           /* a big pack at 10 % ... */
    two[1] = energy_bat(45, 50, CS_DISCHARGING);            /* ... and a small one at 90 % */
    combine(two, 2, &r);
    CHECK(r.pct == 37 && r.nbat == 2);                      /* 55 / 150 Wh; the plain average would say 50 */
    two[0] = energy_bat(120, 100, CS_FULL); two[1] = energy_bat(0, 100, CS_DISCHARGING);
    combine(two, 2, &r);
    CHECK(r.pct == 50);                                     /* the over-full battery cannot hide the empty one */
    two[0] = energy_bat(50, 100, CS_FULL); two[1].energy_now = -1; two[1].energy_full = -1;
    two[1].charge_now = 100; two[1].charge_full = 100; two[1].capacity = 90; two[1].state = CS_FULL;
    two[0].capacity = 50;
    combine(two, 2, &r);
    CHECK(r.pct == 70);                                     /* energy and charge never mixed: average of 50 and 90 */
    two[0].capacity = -1;
    combine(two, 2, &r);
    CHECK(r.avail == AV_NODATA);                            /* nothing comparable left */
    { Battery c[2] = { { -1, -1, -1, -1, 21, CS_UNKNOWN }, { -1, -1, -1, -1, 40, CS_UNKNOWN } }; combine(c, 2, &r); CHECK(r.pct == 31); }
    { Battery c[2] = { { -1, -1, -1, -1, 20, CS_UNKNOWN }, { -1, -1, -1, -1, 20, CS_UNKNOWN } }; combine(c, 2, &r); CHECK(r.pct == 20 && level_for(r.pct) == LV_AMBER); }

    /* charging state across batteries */
    ChargeState st[5] = { CS_CHARGING, CS_DISCHARGING, CS_FULL, CS_NOTCHARGING, CS_UNKNOWN };
    struct { int a, b; ChargeState want; } pairs[] = {
        { 0, 1, CS_CHARGING }, { 1, 2, CS_DISCHARGING }, { 2, 2, CS_FULL }, { 2, 3, CS_NOTCHARGING },
        { 2, 4, CS_UNKNOWN }, { 3, 4, CS_NOTCHARGING }, { 4, 4, CS_UNKNOWN }, { 0, 2, CS_CHARGING } };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        two[0] = energy_bat(50, 100, st[pairs[i].a]); two[1] = energy_bat(50, 100, st[pairs[i].b]);
        combine(two, 2, &r);
        CHECK(r.state == pairs[i].want);
    }

    /* ---- scan: a battery that is not called BAT0 ---- */
    fresh();
    put("BAT1", "type", "Battery\n"); put("BAT1", "capacity", "73\n"); put("BAT1", "status", "Charging\n");
    r = scan_now();
    CHECK(r.avail == AV_OK && r.pct == 73 && r.state == CS_CHARGING && r.nbat == 1 && r.ac == 0);

    fresh();
    put("CMB0", "type", "Battery\n"); put("CMB0", "energy_now", "20000000\n"); put("CMB0", "energy_full", "40000000\n");
    put("CMB0", "status", "Discharging\n");
    r = scan_now();
    CHECK(r.avail == AV_OK && r.pct == 50 && r.state == CS_DISCHARGING);

    /* two batteries, energy based, plus mains */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "energy_now", "10000000\n"); put("BAT0", "energy_full", "100000000\n");
    put("BAT0", "status", "Discharging\n");
    put("BAT1", "type", "Battery\n"); put("BAT1", "energy_now", "45000000\n"); put("BAT1", "energy_full", "50000000\n");
    put("BAT1", "status", "Not charging\n");
    put("AC", "type", "Mains\n"); put("AC", "online", "1\n");
    r = scan_now();
    CHECK(r.avail == AV_OK && r.pct == 37 && r.nbat == 2 && r.ac == 1 && r.state == CS_DISCHARGING);

    /* peripheral batteries (scope Device) are not the machine's battery */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "80\n");
    put("hidpp_battery_0", "type", "Battery\n"); put("hidpp_battery_0", "capacity", "5\n"); put("hidpp_battery_0", "scope", "Device\n");
    r = scan_now();
    CHECK(r.avail == AV_OK && r.pct == 80 && r.nbat == 1);
    fresh();
    put("hidpp_battery_0", "type", "Battery\n"); put("hidpp_battery_0", "capacity", "5\n"); put("hidpp_battery_0", "scope", "Device\n");
    r = scan_now();
    CHECK(r.avail == AV_NONE);                              /* a desktop with only a wireless mouse */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "60\n"); put("BAT0", "scope", "System\n");
    r = scan_now();
    CHECK(r.avail == AV_OK && r.pct == 60);

    /* an empty battery bay is skipped */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "60\n"); put("BAT0", "present", "1\n");
    put("BAT1", "type", "Battery\n"); put("BAT1", "present", "0\n");
    r = scan_now();
    CHECK(r.avail == AV_OK && r.pct == 60 && r.nbat == 1);

    /* no battery at all */
    fresh();
    put("AC", "type", "Mains\n"); put("AC", "online", "1\n");
    r = scan_now();
    CHECK(r.avail == AV_NONE && r.ac == 1);
    fresh();
    r = scan_now();
    CHECK(r.avail == AV_NONE && r.ac == 0);
    scan("/tmp/wmbat-test-does-not-exist", &r);
    CHECK(r.avail == AV_NONE);
    scan("/etc/passwd", &r);                                /* not a directory */
    CHECK(r.avail == AV_NONE);

    /* AC offline, and USB supplies */
    fresh();
    put("AC", "type", "Mains\n"); put("AC", "online", "0\n");
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "50\n");
    r = scan_now();
    CHECK(r.ac == 0 && r.avail == AV_OK);
    put("ucsi-source-psy-1", "type", "USB\n"); put("ucsi-source-psy-1", "online", "1\n");
    r = scan_now();
    CHECK(r.ac == 1);

    /* ---- invalid and unreadable data must never become a number ---- */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "abc\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);
    put("BAT0", "capacity", "101\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);
    put("BAT0", "capacity", "-1\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);
    put("BAT0", "capacity", "\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);
    put("BAT0", "capacity", "50\n");
    r = scan_now(); CHECK(r.avail == AV_OK && r.pct == 50);
    put("BAT0", "energy_now", "garbage\n"); put("BAT0", "energy_full", "100\n");      /* garbage energy: fall back to capacity */
    r = scan_now(); CHECK(r.avail == AV_OK && r.pct == 50);

    /* a battery that reads, next to one that does not: no number at all */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "80\n");
    put("BAT1", "type", "Battery\n"); put("BAT1", "capacity", "nonsense\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);

    /* the type file itself missing or empty: we cannot tell what this is */
    fresh();
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "80\n");
    put("weird", "capacity", "10\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);
    fresh();
    put("BAT0", "type", "\n"); put("BAT0", "capacity", "80\n");
    r = scan_now(); CHECK(r.avail == AV_NODATA);

    /* a file that is a directory (read fails, like a battery vanishing mid-read) */
    fresh();
    put("BAT0", "type", "Battery\n");
    { char p[600]; snprintf(p, sizeof p, "%s/BAT0/capacity", root); mkdir(p, 0755); }
    r = scan_now(); CHECK(r.avail == AV_NODATA);

    /* other types and hidden entries are ignored */
    fresh();
    put("ups0", "type", "UPS\n"); put("ups0", "capacity", "3\n");
    put(".hidden", "type", "Battery\n"); put(".hidden", "capacity", "3\n");
    put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", "90\n"); put("BAT0", "status", "Full\n");
    r = scan_now(); CHECK(r.avail == AV_OK && r.pct == 90 && r.state == CS_FULL);

    /* absurdly many batteries: refuse to guess */
    fresh();
    for (int i = 0; i < MAX_BAT + 1; i++) {
        char n[16];
        snprintf(n, sizeof n, "BAT%d", i);
        put(n, "type", "Battery\n"); put(n, "capacity", "50\n");
    }
    r = scan_now(); CHECK(r.avail == AV_NODATA);

    /* ---- the value on the tile follows the specification end to end ---- */
    {
        int pcts[] = { 100, 40, 39, 20, 19, 0 };
        Level want[] = { LV_TEAL, LV_TEAL, LV_AMBER, LV_AMBER, LV_RED, LV_RED };
        for (int i = 0; i < 6; i++) {
            char num[8];
            fresh();
            snprintf(num, sizeof num, "%d\n", pcts[i]);
            put("BAT0", "type", "Battery\n"); put("BAT0", "capacity", num);
            r = scan_now();
            CHECK(r.avail == AV_OK && r.pct == pcts[i] && level_for(r.pct) == want[i]);
        }
    }

    /* ---- fuzz: random file contents never crash and never give a percentage outside 0..100 ---- */
    srand(12345);
    static const char alphabet[] = "0123456789 -\n\t.xX%abcFullChargingDischarging\0";
    for (int round = 0; round < 300; round++) {
        fresh();
        const char *files[] = { "type", "capacity", "energy_now", "energy_full", "charge_now", "charge_full", "status", "present", "scope", "online" };
        int nsup = 1 + rand() % 3;
        for (int s = 0; s < nsup; s++) {
            char name[16];
            snprintf(name, sizeof name, "S%d", s);
            put(name, "type", rand() % 3 ? "Battery\n" : "Mains\n");
            for (size_t f = 1; f < sizeof files / sizeof files[0]; f++) {
                if (rand() % 3 == 0) continue;
                char junk[40];
                int len = rand() % 20;
                for (int k = 0; k < len; k++) junk[k] = alphabet[rand() % (int)(sizeof alphabet - 1)];
                junk[len] = 0;
                put(name, files[f], rand() % 2 ? junk : "50\n");
            }
        }
        r = scan_now();
        CHECK(r.avail != AV_OK || (r.pct >= 0 && r.pct <= 100 && r.nbat >= 1));
    }

    /* readings compare field by field */
    Reading x = { AV_OK, 50, CS_CHARGING, 1, 0 }, y = x;
    CHECK(reading_eq(&x, &y));
    y.pct = 51; CHECK(!reading_eq(&x, &y));
    y = x; y.ac = 1; CHECK(!reading_eq(&x, &y));

    { char cmd[300]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); if (system(cmd)) return 2; }
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
