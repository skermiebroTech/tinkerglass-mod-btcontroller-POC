// SPDX-License-Identifier: AGPL-3.0-or-later
/* Host test for src/hid.c. Build with:
 *   cc -I gen -I src tests/hid_test.c src/hid.c -o /tmp/hid_test && /tmp/hid_test
 */
#include <stdio.h>
#include <string.h>

#include "hid.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static void test_standard_gamepad(void) {
    /* Report ID 1: 8 buttons, four 8-bit axes X/Y/Z/Rz, 4-bit Hat, 4-bit pad. */
    static const uint8_t desc[] = {
        0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
        0x85, 0x01, 0x09, 0x01, 0xa1, 0x00,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x08, 0x15, 0x00, 0x25, 0x01, 0x95, 0x08, 0x75, 0x01, 0x81, 0x02,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
        0x15, 0x00, 0x25, 0xff, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
        0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x75, 0x04, 0x95, 0x01, 0x81, 0x02,
        0x15, 0x00, 0x25, 0x00, 0x75, 0x04, 0x95, 0x01, 0x81, 0x03,
        0xc0, 0xc0
    };
    hid_map map;
    CHECK(hid_parse(desc, (int)sizeof desc, &map) == 0);
    CHECK(map.uses_ids == 1);
    CHECK(map.nbuttons == 8);
    CHECK(map.nchan == 5);
    CHECK(strcmp(map.labels[0], "X") == 0);
    CHECK(strcmp(map.labels[1], "Y") == 0);
    CHECK(strcmp(map.labels[2], "Z") == 0);
    CHECK(strcmp(map.labels[3], "Rz") == 0);
    CHECK(strcmp(map.labels[4], "Hat") == 0);

    uint8_t report[] = { 0x01, 0x05, 0x80, 0x7f, 0xff, 0x00, 0x03 };
    int chans[TG_BTC_MAX_CHANNELS], nchan, nbuttons;
    uint32_t buttons;
    CHECK(hid_decode(&map, report, (int)sizeof report, chans, &nchan, &buttons, &nbuttons) == 1);
    CHECK(nchan == 5);
    CHECK(nbuttons == 8);
    CHECK(buttons == 0x05);
    CHECK(chans[0] == 16447);   /* 128 of 0..255 */
    CHECK(chans[1] == 16319);   /* 127 of 0..255 */
    CHECK(chans[2] == 32767);
    CHECK(chans[3] == 0);
    CHECK(chans[4] == 14043);   /* 3 of 0..7 */

    uint8_t unknown[] = { 0x02, 0, 0, 0, 0, 0, 0 };
    CHECK(hid_decode(&map, unknown, (int)sizeof unknown, chans, &nchan, &buttons, &nbuttons) == 0);
    uint8_t short_report[] = { 0x01, 0x05 };
    CHECK(hid_decode(&map, short_report, (int)sizeof short_report, chans, &nchan, &buttons, &nbuttons) == 0);
}

static void test_signed_axes_no_id(void) {
    /* No Report ID: two signed 8-bit axes (-127..127), four buttons, 4-bit pad. */
    static const uint8_t desc[] = {
        0x05, 0x01, 0x09, 0x04, 0xa1, 0x01,
        0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x04, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
        0x75, 0x04, 0x95, 0x01, 0x81, 0x03,
        0xc0
    };
    hid_map map;
    CHECK(hid_parse(desc, (int)sizeof desc, &map) == 0);
    CHECK(map.uses_ids == 0);
    CHECK(map.nbuttons == 4);
    CHECK(map.nchan == 2);
    CHECK(strcmp(map.labels[0], "X") == 0);
    CHECK(strcmp(map.labels[1], "Y") == 0);

    uint8_t report[] = { 0x00, 0x81, 0x05 };   /* X centre, Y -127, buttons 1 and 3 */
    int chans[TG_BTC_MAX_CHANNELS], nchan, nbuttons;
    uint32_t buttons;
    CHECK(hid_decode(&map, report, (int)sizeof report, chans, &nchan, &buttons, &nbuttons) == 1);
    CHECK(nchan == 2);
    CHECK(nbuttons == 4);
    CHECK(buttons == 0x05);
    CHECK(chans[0] == 16383);   /* 0 of -127..127 */
    CHECK(chans[1] == 0);       /* -127 of -127..127 */
}

static void test_primary_report(void) {
    /* Report ID 1: two axes. Report ID 2: four buttons. ID 1 stays primary. */
    static const uint8_t desc[] = {
        0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
        0x85, 0x01, 0x09, 0x30, 0x09, 0x31,
        0x15, 0x00, 0x25, 0xff, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
        0x85, 0x02, 0x05, 0x09, 0x19, 0x01, 0x29, 0x04,
        0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
        0xc0
    };
    hid_map map;
    CHECK(hid_parse(desc, (int)sizeof desc, &map) == 0);
    CHECK(map.uses_ids == 1);
    CHECK(map.primary_id == 1);
    CHECK(map.nchan == 2);
    CHECK(map.nbuttons == 0);

    int chans[TG_BTC_MAX_CHANNELS], nchan, nbuttons;
    uint32_t buttons;
    uint8_t gamepad[] = { 0x01, 0x80, 0x00 };
    CHECK(hid_decode(&map, gamepad, (int)sizeof gamepad, chans, &nchan, &buttons, &nbuttons) == 1);
    CHECK(chans[0] == 16447);
    uint8_t other[] = { 0x02, 0x0f };
    CHECK(hid_decode(&map, other, (int)sizeof other, chans, &nchan, &buttons, &nbuttons) == 0);
}

static void test_bad_inputs(void) {
    hid_map map;
    static const uint8_t truncated[] = { 0x05, 0x01, 0x09 };
    CHECK(hid_parse(truncated, (int)sizeof truncated, &map) == -1);
    static const uint8_t empty_desc[] = { 0x05, 0x01, 0x09, 0x04 };
    CHECK(hid_parse(empty_desc, (int)sizeof empty_desc, &map) == -1);
    static const uint8_t too_many[] = {
        0x05, 0x09, 0x19, 0x01, 0x29, 0xff, 0x15, 0x00, 0x25, 0x01,
        0x75, 0x01, 0x95, 0xff, 0x81, 0x02
    };
    CHECK(hid_parse(too_many, (int)sizeof too_many, &map) == -1);
}

int main(void) {
    test_standard_gamepad();
    test_signed_axes_no_id();
    test_primary_report();
    test_bad_inputs();
    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("hid_test: all checks passed\n");
    return 0;
}
