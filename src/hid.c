// SPDX-License-Identifier: AGPL-3.0-or-later
#include "hid.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t usage_page;
    int log_min;
    int log_max;
    uint32_t log_max_u;
    int report_size;
    int report_count;
    int report_id;
} hid_global;

static uint32_t uval(const uint8_t *p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)p[i] << (8 * i);
    return v;
}

static int sval(const uint8_t *p, int n) {
    uint32_t v = uval(p, n);
    if (n == 1 && (v & 0x80u)) v |= 0xffffff00u;
    else if (n == 2 && (v & 0x8000u)) v |= 0xffff0000u;
    return (int)v;
}

static uint32_t full_usage(uint32_t u, uint32_t page) {
    /* A 4-byte Usage item carries its own usage page in the high 16 bits. */
    return u > 0xffffu ? u : ((page & 0xffffu) << 16) | (u & 0xffffu);
}

static const char *axis_label(uint32_t page, uint32_t id) {
    if (page != 0x01) return NULL;
    switch (id) {
        case 0x30: return "X";
        case 0x31: return "Y";
        case 0x32: return "Z";
        case 0x33: return "Rx";
        case 0x34: return "Ry";
        case 0x35: return "Rz";
        case 0x36: return "Slider";
        case 0x37: return "Dial";
        case 0x38: return "Wheel";
        case 0x39: return "Hat";
        default: return NULL;
    }
}

/* Pick the usage for element i of a Report Count item. */
static uint32_t element_usage(const uint32_t *usages, int nusage,
                              int32_t umin, int32_t umax, uint32_t page, int i) {
    if (nusage > 0) {
        uint32_t u = usages[i < nusage ? i : nusage - 1];
        return full_usage(u, page);
    }
    if (umin >= 0 && umax >= umin) {
        int32_t id = umin + i;
        if (id > umax) id = umax;
        return ((page & 0xffffu) << 16) | ((uint32_t)id & 0xffffu);
    }
    return 0;
}

int hid_parse(const uint8_t *desc, int len, hid_map *map) {
    if (!desc || len <= 0 || !map) return -1;
    memset(map, 0, sizeof *map);

    hid_global g;
    memset(&g, 0, sizeof g);
    g.usage_page = 0; g.report_id = 0;
    hid_global stack[4];
    int sp = 0;

    uint32_t usages[32];
    int nusage = 0;
    int32_t umin = -1, umax = -1;
    int report_bits[256];
    memset(report_bits, 0, sizeof report_bits);

    int pos = 0;
    while (pos < len) {
        uint8_t h = desc[pos++];
        if (h == 0xfe) return -1;   /* long item: not used by HID input descriptors */
        int sz = h & 3;
        if (sz == 3) sz = 4;
        if (pos + sz > len) return -1;
        const uint8_t *data = desc + pos;
        int type = (h >> 2) & 3;
        int tag = h >> 4;

        if (type == 1) {   /* Global */
            switch (tag) {
                case 0x0: g.usage_page = uval(data, sz); break;
                case 0x1: g.log_min = sval(data, sz); break;
                case 0x2:
                    g.log_max = sval(data, sz);
                    g.log_max_u = uval(data, sz);
                    break;
                case 0x7: g.report_size = (int)uval(data, sz); break;
                case 0x8:
                    g.report_id = (int)uval(data, sz);
                    if (g.report_id) map->uses_ids = 1;
                    break;
                case 0x9: g.report_count = (int)uval(data, sz); break;
                case 0xa:
                    if (sp >= (int)(sizeof stack / sizeof stack[0])) return -1;
                    stack[sp++] = g;
                    break;
                case 0xb:
                    if (sp <= 0) return -1;
                    g = stack[--sp];
                    break;
                default: break;
            }
        } else if (type == 2) {   /* Local */
            switch (tag) {
                case 0x0:
                    if (nusage < (int)(sizeof usages / sizeof usages[0])) usages[nusage++] = uval(data, sz);
                    break;
                case 0x1: umin = (int32_t)uval(data, sz); break;
                case 0x2: umax = (int32_t)uval(data, sz); break;
                default: break;
            }
        } else if (type == 0) {   /* Main */
            if (tag == 0x8) {     /* Input */
                uint32_t flags = uval(data, sz);
                int constant = (flags & 0x01u) != 0;
                int variable = (flags & 0x02u) != 0;
                int rid = g.report_id & 0xff;
                int count = g.report_count;
                int size = g.report_size;
                if (count < 0 || count > 4096 || size < 0 || size > 32 ||
                    (long long)count * size > 65536)
                    return -1;
                int base = report_bits[rid];
                for (int i = 0; i < count; i++) {
                    int off = base + i * size;
                    if (constant || size == 0) continue;
                    if (map->nfields >= TG_BTC_HID_MAX_FIELDS) return -1;
                    uint32_t u = element_usage(usages, nusage, umin, umax, g.usage_page, i);
                    uint32_t upage = u >> 16;
                    uint32_t uid = u & 0xffffu;
                    hid_field *f = &map->fields[map->nfields];
                    memset(f, 0, sizeof *f);
                    f->report_id = rid;
                    f->bit_offset = off;
                    f->bit_size = size;
                    f->log_min = g.log_min;
                    f->log_max = g.log_max;
                    /* Some descriptors write an unsigned max of 0xff with a 1-byte item. */
                    if (f->log_max < f->log_min && f->log_min >= 0 &&
                        (int)g.log_max_u > f->log_min)
                        f->log_max = (int)g.log_max_u;
                    if (variable && (size == 1 || upage == 0x09)) {
                        if (map->nbuttons >= TG_BTC_HID_MAX_BUTTONS) return -1;
                        f->is_button = 1;
                        f->index = map->nbuttons++;
                    } else if (variable) {
                        if (map->nchan >= TG_BTC_MAX_CHANNELS) return -1;
                        f->is_button = 0;
                        f->index = map->nchan;
                        const char *lbl = axis_label(upage, uid);
                        if (lbl) snprintf(map->labels[map->nchan], sizeof map->labels[0], "%s", lbl);
                        else snprintf(map->labels[map->nchan], sizeof map->labels[0], "ch %d", map->nchan);
                        map->nchan++;
                    } else {
                        /* Array input (for example a hat selector or key array): show
                         * it as a channel when it is not a constant pad. */
                        f->is_button = 0;
                        if (map->nchan >= TG_BTC_MAX_CHANNELS) return -1;
                        f->index = map->nchan++;
                        snprintf(map->labels[f->index], sizeof map->labels[0], "ch %d", f->index);
                    }
                    map->nfields++;
                }
                report_bits[rid] = base + count * size;
            } else if (tag == 0x9 || tag == 0xb) {
                int rid = g.report_id & 0xff;
                if (g.report_count < 0 || g.report_size < 0) return -1;
                report_bits[rid] += g.report_count * g.report_size;
            }
            /* Every Main item clears the local state. */
            nusage = 0; umin = umax = -1;
        }
        pos += sz;
    }
    if (map->nfields == 0) return -1;

    /* Keep only the primary input report. A gamepad descriptor often also has
     * a consumer or battery report; those notifications must not reset the
     * gamepad channels and buttons to zero. */
    int score[256];
    memset(score, 0, sizeof score);
    for (int i = 0; i < map->nfields; i++) {
        int rid = map->fields[i].report_id & 0xff;
        score[rid] += map->fields[i].is_button ? 1 : 8;
    }
    int primary = 0;
    for (int rid = 1; rid < 256; rid++)
        if (score[rid] > score[primary]) primary = rid;
    map->primary_id = map->uses_ids ? primary : 0;

    char old_labels[TG_BTC_MAX_CHANNELS][12];
    memcpy(old_labels, map->labels, sizeof old_labels);
    map->nchan = 0;
    map->nbuttons = 0;
    int out = 0;
    for (int i = 0; i < map->nfields; i++) {
        hid_field f = map->fields[i];
        if (f.report_id != map->primary_id) continue;
        if (f.is_button) {
            f.index = map->nbuttons++;
        } else {
            int old = f.index;
            f.index = map->nchan;
            if (old >= 0 && old < TG_BTC_MAX_CHANNELS &&
                f.index < TG_BTC_MAX_CHANNELS)
                memcpy(map->labels[f.index], old_labels[old], sizeof map->labels[0]);
            map->nchan++;
        }
        map->fields[out++] = f;
    }
    map->nfields = out;
    return 0;
}

static uint32_t get_bits(const uint8_t *p, int nbytes, int bitoff, int nbits) {
    if (bitoff < 0 || nbits <= 0 || nbits > 32) return 0;
    uint32_t v = 0;
    for (int i = 0; i < nbits; i++) {
        int bp = bitoff + i;
        int byte = bp / 8, bit = bp % 8;
        if (byte >= nbytes) return v;
        if ((p[byte] >> bit) & 1) v |= (uint32_t)1 << i;
    }
    return v;
}

int hid_decode(const hid_map *map, const uint8_t *report, int len,
               int *chans, int *nchan, uint32_t *buttons, int *nbuttons) {
    if (!map || !report || len <= 0) return 0;
    int rid = 0;
    const uint8_t *payload = report;
    int plen = len;
    if (map->uses_ids) {
        rid = report[0];
        payload = report + 1;
        plen = len - 1;
    }
    if (rid != map->primary_id || plen < 0) return 0;

    int need_bits = 0, any = 0;
    for (int i = 0; i < map->nfields; i++) {
        const hid_field *f = &map->fields[i];
        if (f->report_id != rid) continue;
        any = 1;
        int end = f->bit_offset + f->bit_size;
        if (end > need_bits) need_bits = end;
    }
    if (!any || plen * 8 < need_bits) return 0;

    for (int i = 0; i < TG_BTC_MAX_CHANNELS; i++) chans[i] = 0;
    *nchan = map->nchan;
    *buttons = 0;
    *nbuttons = map->nbuttons;
    int matched = 0;

    for (int i = 0; i < map->nfields; i++) {
        const hid_field *f = &map->fields[i];
        if (f->report_id != rid) continue;
        if (f->bit_offset + f->bit_size > plen * 8) continue;
        uint32_t raw = get_bits(payload, plen, f->bit_offset, f->bit_size);
        if (f->is_button) {
            if (raw) *buttons |= (uint32_t)1 << f->index;
            matched = 1;
        } else {
            int64_t v = raw;
            if (f->log_min < 0 && f->bit_size > 0 && f->bit_size < 64) {
                uint64_t sign = 1ULL << (f->bit_size - 1);
                if (v & (int64_t)sign) v -= (int64_t)(sign << 1);
            }
            int64_t lo = f->log_min, hi = f->log_max;
            if (hi <= lo) continue;
            if (v < lo) v = lo;
            if (v > hi) v = hi;
            int norm = (int)((v - lo) * 32767 / (hi - lo));
            if (norm < 0) norm = 0;
            if (norm > 32767) norm = 32767;
            if (f->index >= 0 && f->index < TG_BTC_MAX_CHANNELS)
                chans[f->index] = norm;
            matched = 1;
        }
    }
    return matched;
}
