/**
 * Pure record codecs of the Breath heater. Each record has an explicit little-endian layout with a schema version and
 * a CRC-32, never a padded C struct. The filter record carries schema, generation, lifetime seconds, and replacement
 * baseline. The fault list carries schema, sequence, and up to ten newest-first entries. The latch carries schema,
 * fault code, and fault sequence. A malformed latch decodes to BREATH_FAULT_LATCH_UNREADABLE so the caller refuses
 * heat (amendment U9).
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2; amendments U8 and U9.
 */
#include <string.h>

#include "breath_persist.h"

/** Bytes of the filter record: version, generation, lifetime, baseline, checksum. */
#define FILTER_LEN 25
/** Bytes of the latch record: version, code, sequence, checksum. */
#define LATCH_LEN 10
/** Bytes before the entries of the fault list: version, sequence, count. */
#define FAULTS_HEADER_LEN 6
/** Bytes of the checksum that ends every record. */
#define CRC_LEN 4
/** Detector measurements kept per persisted fault entry; the record cap allows no more. */
#define PERSIST_MEASUREMENT_MAX 3
/** Bytes of one fault entry before its measurements: seq, code, boot, uptime, mode, target, chamber, element, flags, count. */
#define FAULT_ENTRY_HEADER_LEN 22
/** Bytes of one persisted measurement: name, value, valid. */
#define FAULT_MEASUREMENT_LEN 25
/** Bytes of one persisted fault entry. */
#define FAULT_ENTRY_LEN (FAULT_ENTRY_HEADER_LEN + PERSIST_MEASUREMENT_MAX * FAULT_MEASUREMENT_LEN)
/** Bytes of the largest fault list: header, ten entries, checksum. */
#define FAULTS_LEN (FAULTS_HEADER_LEN + BREATH_FAULT_HISTORY_MAX * FAULT_ENTRY_LEN + CRC_LEN)
/** Bits of the entry flags byte. */
#define FLAG_CHAMBER_OK 0x01u /**< chamber_dc holds a value. */
#define FLAG_ELEMENT_OK 0x02u /**< element_dc holds a value. */
#define FLAG_HEATER_ON 0x04u  /**< Heater command was on. */
#define FLAG_BLOWER_ON 0x08u  /**< Blower command was on. */

/** Writes a 16-bit value little endian. */
static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/** Reads a 16-bit little-endian value. */
static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/** Writes a 32-bit value little endian. */
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/** Reads a 32-bit little-endian value. */
static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/** Writes a 64-bit value little endian. */
static void put_u64(uint8_t *p, uint64_t v)
{
    uint8_t i; /**< Byte index. */

    for (i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

/** Reads a 64-bit little-endian value. */
static uint64_t get_u64(const uint8_t *p)
{
    uint64_t v = 0; /**< Value under construction. */
    uint8_t i;      /**< Byte index. */

    for (i = 0; i < 8; i++) {
        v |= (uint64_t)p[i] << (8u * i);
    }
    return v;
}

/** CRC-32/ISO-HDLC of n bytes. Detects every single-byte change and every version or length mismatch it guards. */
static uint32_t crc32_bytes(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu; /**< Running CRC. */
    size_t i;                   /**< Byte index. */
    int b;                      /**< Bit index. */

    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (b = 0; b < 8; b++) {
            crc = (crc & 1u) != 0 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

/** Writes the CRC of the first payload_len bytes into the last four bytes of buf. */
static void put_crc(uint8_t *buf, size_t payload_len)
{
    put_u32(buf + payload_len, crc32_bytes(buf, payload_len));
}

/** Returns the decoded fault code when it is inside the enum, else BREATH_FAULT_CODE_NONE. */
static bool fault_code_valid(uint8_t code)
{
    return code < (uint8_t)BREATH_FAULT_COUNT;
}

/** Returns the used seconds of a record, clamped at zero. */
static uint64_t used_seconds(const breath_filter_record_t *record)
{
    return record->lifetime_s >= record->baseline_s ? record->lifetime_s - record->baseline_s : 0;
}

size_t breath_filter_encode(const breath_filter_record_t *record, uint8_t *buf, size_t cap)
{
    if (record == NULL || buf == NULL || cap < FILTER_LEN) {
        return 0;
    }
    buf[0] = BREATH_RECORD_VERSION;
    put_u32(buf + 1, record->generation);
    put_u64(buf + 5, record->lifetime_s);
    put_u64(buf + 13, record->baseline_s);
    put_crc(buf, FILTER_LEN - CRC_LEN);
    return FILTER_LEN;
}

breath_decode_t breath_filter_decode(const uint8_t *buf, size_t len, breath_filter_record_t *record)
{
    breath_filter_record_t out; /**< Record under construction. */

    if (buf == NULL || record == NULL) {
        return BREATH_DECODE_ABSENT;
    }
    if (len == 0) {
        return BREATH_DECODE_ABSENT;
    }
    if (len != FILTER_LEN) {
        return BREATH_DECODE_BAD_LENGTH;
    }
    if (buf[0] != BREATH_RECORD_VERSION) {
        return BREATH_DECODE_BAD_VERSION;
    }
    if (get_u32(buf + FILTER_LEN - CRC_LEN) != crc32_bytes(buf, FILTER_LEN - CRC_LEN)) {
        return BREATH_DECODE_BAD_CHECKSUM;
    }
    memset(&out, 0, sizeof(out));
    out.version = buf[0];
    out.generation = get_u32(buf + 1);
    out.lifetime_s = get_u64(buf + 5);
    out.baseline_s = get_u64(buf + 13);
    out.used_s = used_seconds(&out);
    *record = out;
    return BREATH_DECODE_OK;
}

/** Encodes one fault entry at p. Returns the bytes written. */
static size_t fault_entry_encode(uint8_t *p, const breath_fault_entry_t *entry)
{
    uint8_t flags = 0;      /**< Packed validity and command bits. */
    uint8_t stored = entry->measurement_count; /**< Measurements that fit the record. */
    uint8_t i;              /**< Measurement index. */

    if (stored > PERSIST_MEASUREMENT_MAX) {
        stored = PERSIST_MEASUREMENT_MAX;
    }
    memset(p, 0, FAULT_ENTRY_LEN);
    flags |= entry->chamber_ok ? FLAG_CHAMBER_OK : 0;
    flags |= entry->element_ok ? FLAG_ELEMENT_OK : 0;
    flags |= entry->heater_on ? FLAG_HEATER_ON : 0;
    flags |= entry->blower_on ? FLAG_BLOWER_ON : 0;
    put_u32(p, entry->seq);
    p[4] = (uint8_t)entry->code;
    put_u32(p + 5, entry->boot_id);
    put_u32(p + 9, entry->uptime_s);
    p[13] = (uint8_t)entry->mode;
    put_u16(p + 14, (uint16_t)entry->target_c);
    put_u16(p + 16, (uint16_t)entry->chamber_dc);
    put_u16(p + 18, (uint16_t)entry->element_dc);
    p[20] = flags;
    p[21] = stored;
    p += FAULT_ENTRY_HEADER_LEN;
    for (i = 0; i < stored; i++) {
        uint64_t bits = 0; /**< IEEE-754 bits of the measurement value. */
        size_t n = strnlen(entry->measurements[i].name, BREATH_MEASUREMENT_NAME_LEN); /**< Name length. */

        memset(p, 0, BREATH_MEASUREMENT_NAME_LEN);
        memcpy(p, entry->measurements[i].name, n);
        memcpy(&bits, &entry->measurements[i].value, sizeof(bits));
        put_u64(p + BREATH_MEASUREMENT_NAME_LEN, bits);
        p[BREATH_MEASUREMENT_NAME_LEN + 8] = entry->measurements[i].valid ? 1u : 0u;
        p += FAULT_MEASUREMENT_LEN;
    }
    return FAULT_ENTRY_LEN;
}

size_t breath_faults_encode(const breath_faults_record_t *record, uint8_t *buf, size_t cap)
{
    uint8_t *p;   /**< Write cursor. */
    uint8_t i;    /**< Entry index. */
    size_t need;  /**< Encoded length. */

    if (record == NULL || buf == NULL || record->count > BREATH_FAULT_HISTORY_MAX) {
        return 0;
    }
    need = FAULTS_HEADER_LEN + (size_t)record->count * FAULT_ENTRY_LEN + CRC_LEN;
    if (cap < need || need > BREATH_RECORD_FAULTS_MAX) {
        return 0;
    }
    buf[0] = BREATH_RECORD_VERSION;
    put_u32(buf + 1, record->sequence);
    buf[5] = record->count;
    p = buf + FAULTS_HEADER_LEN;
    for (i = 0; i < record->count; i++) {
        const breath_fault_entry_t *entry = &record->entries[i]; /**< Entry under encoding. */

        if (!fault_code_valid((uint8_t)entry->code) || (uint8_t)entry->mode > (uint8_t)BREATH_MODE_OFF ||
            entry->measurement_count > BREATH_FAULT_MEASUREMENT_MAX) {
            return 0;
        }
        p += fault_entry_encode(p, entry);
    }
    put_crc(buf, (size_t)(p - buf));
    return need;
}

/** Decodes one fault entry from p. Returns false when a field is outside its range. */
static bool fault_entry_decode(const uint8_t *p, breath_fault_entry_t *entry)
{
    uint8_t flags; /**< Packed validity and command bits. */
    uint8_t stored;/**< Stored measurement count. */
    uint8_t i;     /**< Measurement index. */

    memset(entry, 0, sizeof(*entry));
    entry->seq = get_u32(p);
    entry->code = (breath_fault_code_t)p[4];
    entry->boot_id = get_u32(p + 5);
    entry->uptime_s = get_u32(p + 9);
    entry->mode = (breath_mode_t)p[13];
    entry->target_c = (int16_t)get_u16(p + 14);
    entry->chamber_dc = (int16_t)get_u16(p + 16);
    entry->element_dc = (int16_t)get_u16(p + 18);
    flags = p[20];
    stored = p[21];
    if (!fault_code_valid((uint8_t)entry->code) || (uint8_t)entry->mode > (uint8_t)BREATH_MODE_OFF ||
        stored > PERSIST_MEASUREMENT_MAX) {
        return false;
    }
    entry->chamber_ok = (flags & FLAG_CHAMBER_OK) != 0;
    entry->element_ok = (flags & FLAG_ELEMENT_OK) != 0;
    entry->heater_on = (flags & FLAG_HEATER_ON) != 0;
    entry->blower_on = (flags & FLAG_BLOWER_ON) != 0;
    entry->measurement_count = stored;
    p += FAULT_ENTRY_HEADER_LEN;
    for (i = 0; i < stored; i++) {
        uint64_t bits; /**< IEEE-754 bits of the measurement value. */

        if (memchr(p, '\0', BREATH_MEASUREMENT_NAME_LEN) == NULL) {
            return false;
        }
        memcpy(entry->measurements[i].name, p, BREATH_MEASUREMENT_NAME_LEN);
        bits = get_u64(p + BREATH_MEASUREMENT_NAME_LEN);
        memcpy(&entry->measurements[i].value, &bits, sizeof(bits));
        entry->measurements[i].valid = p[BREATH_MEASUREMENT_NAME_LEN + 8] != 0;
        p += FAULT_MEASUREMENT_LEN;
    }
    return true;
}

breath_decode_t breath_faults_decode(const uint8_t *buf, size_t len, breath_faults_record_t *record)
{
    breath_faults_record_t out; /**< Record under construction. */
    const uint8_t *p;           /**< Read cursor. */
    uint8_t i;                  /**< Entry index. */

    if (buf == NULL || record == NULL) {
        return BREATH_DECODE_ABSENT;
    }
    if (len == 0) {
        return BREATH_DECODE_ABSENT;
    }
    if (len < FAULTS_HEADER_LEN + CRC_LEN) {
        return BREATH_DECODE_BAD_LENGTH;
    }
    if (buf[0] != BREATH_RECORD_VERSION) {
        return BREATH_DECODE_BAD_VERSION;
    }
    if (buf[5] > BREATH_FAULT_HISTORY_MAX) {
        return BREATH_DECODE_BAD_VALUE;
    }
    if (len != FAULTS_HEADER_LEN + (size_t)buf[5] * FAULT_ENTRY_LEN + CRC_LEN) {
        return BREATH_DECODE_BAD_LENGTH;
    }
    if (get_u32(buf + len - CRC_LEN) != crc32_bytes(buf, len - CRC_LEN)) {
        return BREATH_DECODE_BAD_CHECKSUM;
    }
    memset(&out, 0, sizeof(out));
    out.version = buf[0];
    out.sequence = get_u32(buf + 1);
    out.count = buf[5];
    p = buf + FAULTS_HEADER_LEN;
    for (i = 0; i < out.count; i++) {
        if (!fault_entry_decode(p, &out.entries[i])) {
            return BREATH_DECODE_BAD_VALUE;
        }
        p += FAULT_ENTRY_LEN;
    }
    *record = out;
    return BREATH_DECODE_OK;
}

size_t breath_latch_encode(const breath_latch_record_t *record, uint8_t *buf, size_t cap)
{
    if (record == NULL || buf == NULL || cap < LATCH_LEN || !fault_code_valid((uint8_t)record->code)) {
        return 0;
    }
    buf[0] = BREATH_RECORD_VERSION;
    buf[1] = (uint8_t)record->code;
    put_u32(buf + 2, record->sequence);
    put_crc(buf, LATCH_LEN - CRC_LEN);
    return LATCH_LEN;
}

breath_decode_t breath_latch_decode(const uint8_t *buf, size_t len, breath_latch_record_t *record)
{
    breath_decode_t result = BREATH_DECODE_OK; /**< Outcome returned to the caller. */
    breath_latch_record_t out;                 /**< Record under construction. */

    if (buf == NULL || record == NULL) {
        return BREATH_DECODE_ABSENT;
    }
    memset(&out, 0, sizeof(out));
    if (len == 0) {
        return BREATH_DECODE_ABSENT;
    }
    if (len != LATCH_LEN) {
        result = BREATH_DECODE_BAD_LENGTH;
    } else if (buf[0] != BREATH_RECORD_VERSION) {
        result = BREATH_DECODE_BAD_VERSION;
    } else if (get_u32(buf + LATCH_LEN - CRC_LEN) != crc32_bytes(buf, LATCH_LEN - CRC_LEN)) {
        result = BREATH_DECODE_BAD_CHECKSUM;
    } else if (!fault_code_valid(buf[1])) {
        result = BREATH_DECODE_BAD_VALUE;
    }
    if (result != BREATH_DECODE_OK) {
        /* Amendment U9: any unreadable latch record presents as latch_unreadable, and heating stays refused. */
        out.version = BREATH_RECORD_VERSION;
        out.code = BREATH_FAULT_LATCH_UNREADABLE;
        out.sequence = 0;
        out.valid = false;
        *record = out;
        return result;
    }
    out.version = buf[0];
    out.code = (breath_fault_code_t)buf[1];
    out.sequence = get_u32(buf + 2);
    out.valid = true;
    *record = out;
    return BREATH_DECODE_OK;
}

bool breath_filter_commit_due(uint64_t now_s, uint64_t last_commit_s)
{
    /* Unsigned subtraction gives the elapsed seconds across a 64-bit wrap without overflow. */
    return (uint64_t)(now_s - last_commit_s) >= BREATH_FILTER_COMMIT_MIN_S;
}
