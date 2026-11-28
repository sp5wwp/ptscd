#ifndef __PTSCD_H__
#define __PTSCD_H__

/**
 * PTSCD reference implementation, see doc/main.md for the specification.
 *
 * Part 1 (editable, one littlefs file per chunk) is handled by the ptscd_*()
 * functions operating on a ptscd_t handle.
 * Part 2 (read-only image) is produced by ptscd_export_p2() and read back,
 * in place, by ptscd_p2_parse().
 *
 * All on-disk structures below are packed and use the host byte order,
 * so this code requires a little-endian host (x86, ARM Cortex-M).
 *
 * Target: OpenRTX, mostly STM32 (Cortex-M4). The Part 1 functions only use
 * small stack buffers and littlefs. ptscd_export_p2() loads the whole codeplug
 * into RAM and is meant for a PC-side tool or a device with enough memory.
 * Part 2 images are 4-byte aligned, so ptscd_p2_parse() can work directly on
 * memory-mapped flash.
 */

#include <stdlib.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

#include "littlefs/lfs.h"

#include "modes.h"

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
#error "PTSCD on-disk structures require a little-endian host"
#endif

/*******************************
 * Constants
 *******************************/

#define PTSCD_MAGIC_P1      "PTSCD 1.0 p1"
#define PTSCD_MAGIC_P2      "PTSCD 1.0 p2"
#define PTSCD_MAGIC_LEN     12

#define PTSCD_NO_REF8       0xFFu           /**< "no reference" for 1-byte references */
#define PTSCD_NO_REF16      0xFFFFu         /**< "no reference" for 2-byte references */

/** Channel flags */
#define PTSCD_FLAG_ACTIVE       (1u << 0)   /**< Cleared: deleted entry */
#define PTSCD_FLAG_SKIP_SCAN    (1u << 1)
#define PTSCD_FLAG_INHIBIT_TX   (1u << 2)
#define PTSCD_FLAG_FAVORITE     (1u << 3)
#define PTSCD_FLAG_ENCRYPTED    (1u << 4)
#define PTSCD_FLAG_SIGNED       (1u << 5)
#define PTSCD_FLAG_DIRECT       (1u << 6)   /**< 0: via repeater, 1: direct */

/** Channel width (BW field) */
typedef enum
{
    PTSCD_BW_100HZ   = 0,
    PTSCD_BW_2K7     = 1,
    PTSCD_BW_6K25    = 2,
    PTSCD_BW_12K5    = 3,
    PTSCD_BW_25K     = 4,
    PTSCD_BW_180K    = 5,   /**< broadcast FM */
    PTSCD_BW_125K    = 6,   /**< LoRa */
    PTSCD_BW_250K    = 7,   /**< LoRa */
    PTSCD_BW_500K    = 8,   /**< LoRa */
} PTSCD_BW_e;

/** Tone IDs (Tone_RX, Tone_TX) */
#define PTSCD_TONE_NONE         0
#define PTSCD_TONE_CTCSS_FIRST  1
#define PTSCD_TONE_CTCSS_COUNT  50
#define PTSCD_TONE_DCS_FIRST    0x40
#define PTSCD_TONE_DCS_COUNT    104

/** ToneFlags bits */
#define PTSCD_TONE_RX_DCS_INV   (1u << 0)
#define PTSCD_TONE_TX_DCS_INV   (1u << 1)

/** Encryption/authentication algorithms */
typedef enum
{
    PTSCD_ALG_SCRAMBLER = 0x00,
    PTSCD_ALG_AES       = 0x01,
    PTSCD_ALG_RC4       = 0x02,
    PTSCD_ALG_TEA1      = 0x03,
    PTSCD_ALG_TEA2      = 0x04,
    PTSCD_ALG_TEA3      = 0x05,
    PTSCD_ALG_TEA4      = 0x06,
    PTSCD_ALG_ECDSA     = 0x07,     /**< secp256r1 */
} PTSCD_Alg_e;

/** Contact kinds */
typedef enum
{
    PTSCD_KIND_DMR_TG       = 0x00,
    PTSCD_KIND_DMR_PRIVATE  = 0x01,
    PTSCD_KIND_M17_STATION  = 0x02,
    PTSCD_KIND_M17_REFL     = 0x03,
    PTSCD_KIND_TETRA_ISSI   = 0x04,
    PTSCD_KIND_TETRA_GSSI   = 0x05,
    PTSCD_KIND_P25_TG       = 0x06,
    PTSCD_KIND_NXDN_TG      = 0x07,
    PTSCD_KIND_DPMR_ID      = 0x08,
} PTSCD_Kind_e;

/** Zone kinds */
typedef enum
{
    PTSCD_ZONE_ZONE      = 0,
    PTSCD_ZONE_SCAN_LIST = 1,
} PTSCD_ZoneKind_e;

/** DMR CC/TS byte helpers */
#define PTSCD_DMR_CCTS(cc, ts2, priv)   ((uint8_t)((((priv) & 1u) << 5) | (((cc) & 0xFu) << 1) | ((ts2) & 1u)))
#define PTSCD_DMR_CC(ccts)              (((ccts) >> 1) & 0xFu)
#define PTSCD_DMR_TS2(ccts)             ((ccts) & 1u)
#define PTSCD_DMR_PRIVATE(ccts)         (((ccts) >> 5) & 1u)

/*******************************
 * Per-mode data (9 bytes)
 *******************************/

typedef struct __attribute__((packed)) { uint8_t tone_rx, tone_tx, bw, tone_flags, encr_key; } ptscd_fm_t;
typedef struct __attribute__((packed)) { uint8_t bw; } ptscd_bw_only_t;               /**< AM, LSB, USB */
typedef struct __attribute__((packed)) { uint8_t bw, sideband; } ptscd_cw_t;
typedef struct __attribute__((packed)) { uint16_t baud, shift; uint8_t reverse; } ptscd_rtty_t;
typedef struct __attribute__((packed)) { uint8_t modem; } ptscd_aprs_t;
typedef struct __attribute__((packed)) { uint8_t dgid_rx, dgid_tx, type; } ptscd_ysf_t;
typedef struct __attribute__((packed)) { uint8_t cc_ts; uint8_t tg[3]; uint8_t encr_key; } ptscd_dmr_t;
typedef struct __attribute__((packed)) { uint16_t nac, tgid; uint8_t encr_key; } ptscd_p25_t;
typedef struct __attribute__((packed)) { uint8_t ran; uint16_t tg; uint8_t encr_key; } ptscd_nxdn_t;
typedef struct __attribute__((packed)) { uint8_t issi[3], gssi[3]; uint8_t call_type, encr_key; } ptscd_tetra_t;
typedef struct __attribute__((packed)) { uint8_t baud; uint8_t ric[3]; } ptscd_pocsag_t;
typedef struct __attribute__((packed)) { uint8_t colour_code[3], id[3]; uint8_t encr_key; } ptscd_dpmr_t;
typedef struct __attribute__((packed)) { uint16_t ur_ref, rpt1_ref, rpt2_ref; } ptscd_dstar_t;
typedef struct __attribute__((packed)) { uint8_t sf, bw, cr, sync_word; uint16_t preamble; } ptscd_lora_t;
typedef struct __attribute__((packed)) { uint8_t can; uint8_t dst[6]; uint8_t encr_key, sign_key; } ptscd_m17_t;
typedef struct __attribute__((packed)) { uint8_t submode, sideband; } ptscd_freedv_t;

typedef union __attribute__((packed))
{
    uint8_t         raw[9];
    ptscd_fm_t      fm;
    ptscd_bw_only_t am, ssb;
    ptscd_cw_t      cw;
    ptscd_rtty_t    rtty;
    ptscd_aprs_t    aprs;
    ptscd_ysf_t     ysf;
    ptscd_dmr_t     dmr;
    ptscd_p25_t     p25;
    ptscd_nxdn_t    nxdn;
    ptscd_tetra_t   tetra;
    ptscd_pocsag_t  pocsag;
    ptscd_dpmr_t    dpmr;
    ptscd_dstar_t   dstar;
    ptscd_lora_t    lora;
    ptscd_m17_t     m17;
    ptscd_freedv_t  freedv;
} ptscd_per_mode_t;

/*******************************
 * Chunk entries
 *******************************/

/** META chunk contents, without its CRC */
typedef struct __attribute__((packed))
{
    uint32_t created_at;        /**< Unsigned unix epoch */
    char author[32];            /**< UTF-8, zero-padded */
    char tool_version[16];      /**< UTF-8, zero-padded */
} ptscd_meta_t;

/** CDAT entry */
typedef struct __attribute__((packed))
{
    uint64_t freq_rx;           /**< Hz */
    uint64_t freq_tx;           /**< Hz */
    uint8_t rf_power;           /**< 0.25 dBm steps */
    uint8_t mode;               /**< PTSCD_Modes_e */
    uint16_t flags;             /**< PTSCD_FLAG_* */
    uint16_t name_ref;          /**< NAME entry or PTSCD_NO_REF16 */
    ptscd_per_mode_t per_mode;
    uint8_t pad;
} ptscd_channel_t;

/** NAME entry */
typedef struct __attribute__((packed))
{
    char name[32];              /**< UTF-8, zero-padded, not necessarily null-terminated */
} ptscd_name_t;

/** KEYS entry */
typedef struct __attribute__((packed))
{
    uint8_t algorithm;          /**< PTSCD_Alg_e */
    uint8_t key_len;            /**< Bytes, 1 to 32 */
    uint8_t key[32];
    uint8_t pad[2];
} ptscd_key_t;

/** DIAL entry */
typedef struct __attribute__((packed))
{
    uint16_t name_ref;
    uint16_t chan_ref;          /**< Mandatory */
    uint8_t key_ref;            /**< Overrides the channel's EncrKey */
    uint8_t pad;
    uint16_t cont_ref;          /**< Overrides the channel's destination */
} ptscd_dial_t;

/** CONT entry */
typedef struct __attribute__((packed))
{
    uint8_t kind;               /**< PTSCD_Kind_e */
    uint8_t id[6];              /**< Unsigned 48-bit, little-endian */
    uint16_t name_ref;
    uint8_t pad[3];
} ptscd_contact_t;

/** ZONE entry */
typedef struct __attribute__((packed))
{
    uint16_t name_ref;
    uint8_t kind;               /**< PTSCD_ZoneKind_e */
    uint8_t pad;
    uint16_t first_member;
    uint16_t member_count;
} ptscd_zone_t;

/** ZONE member (2 bytes, packed so that it can be read from any address) */
typedef struct __attribute__((packed))
{
    uint16_t chan_ref;          /**< CDAT entry */
} ptscd_member_t;

/** Chunks stored as separate Part 1 files */
typedef enum
{
    PTSCD_CDAT = 0,
    PTSCD_NAME,
    PTSCD_KEYS,
    PTSCD_DIAL,
    PTSCD_CONT,
    PTSCD_ZONE,
    PTSCD_CHUNK_COUNT,
} ptscd_chunk_e;

/*******************************
 * Part 1 (littlefs)
 *******************************/

/** Handle to a Part 1 codeplug */
typedef struct
{
    lfs_t *lfs;
    ptscd_meta_t meta;
} ptscd_t;

/**
 * All functions returning int return 0 on success or a negative errno value:
 * -EINVAL for bad arguments, -ENOENT for a missing chunk or entry,
 * -EBADMSG for a malformed or corrupted codeplug, -ENOSPC when a chunk is full,
 * or a littlefs error converted to errno.
 */

/** Create an empty Part 1 codeplug: meta.bin, cdat.bin and name.bin. */
int ptscd_create(ptscd_t *ptscd, lfs_t *lfs, const ptscd_meta_t *meta);

/** Open an existing Part 1 codeplug, checking MAGIC, sizes and CRCs of all chunk files. */
int ptscd_open(ptscd_t *ptscd, lfs_t *lfs);

/** Number of entries in a chunk, including deleted ones. A missing optional chunk has 0. */
int ptscd_count(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t *count);

/** Read entry idx of a chunk into entry (its size depends on the chunk). */
int ptscd_get(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t idx, void *entry);

/** Append an entry, creating the chunk file if needed. Not for ZONE. */
int ptscd_add(ptscd_t *ptscd, ptscd_chunk_e chunk, const void *entry, uint16_t *idx);

/** Overwrite entry idx in place. Not for ZONE. */
int ptscd_set(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t idx, const void *entry);

/** Mark entry idx as deleted. Not for ZONE. */
int ptscd_del(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t idx);

/** Rewrite zone.bin as a whole. num_zones == 0 removes the file. */
int ptscd_zone_write(ptscd_t *ptscd, const ptscd_zone_t *zones, uint16_t num_zones,
                     const uint16_t *members, uint16_t num_members);

/** Read member idx of the shared ZONE member array. */
int ptscd_zone_member(ptscd_t *ptscd, uint16_t idx, uint16_t *chan_ref);

/**
 * Convert the Part 1 codeplug to a Part 2 image: deleted entries are dropped,
 * references are renumbered and contacts are sorted.
 * On success *image is allocated with malloc() and must be freed by the caller.
 */
int ptscd_export_p2(ptscd_t *ptscd, uint8_t **image, size_t *len);

/*******************************
 * Part 2 (in-memory image)
 *******************************/

/** Pointers into a Part 2 image. Optional chunks that are absent have a count of 0. */
typedef struct
{
    const ptscd_meta_t *meta;
    const ptscd_channel_t *channels;    uint16_t num_channels;
    const ptscd_name_t *names;          uint16_t num_names;
    const ptscd_key_t *keys;            uint8_t  num_keys;
    const ptscd_dial_t *dials;          uint16_t num_dials;
    const ptscd_contact_t *contacts;    uint16_t num_contacts;
    const ptscd_zone_t *zones;          uint16_t num_zones;
    const ptscd_member_t *members;      uint16_t num_members;
} ptscd_p2_t;

/**
 * Parse and fully validate a Part 2 image in place (no copies are made).
 * On failure, *why (if not NULL) points to a static description of the first problem found.
 */
int ptscd_p2_parse(const uint8_t *image, size_t len, ptscd_p2_t *p2, const char **why);

/** Binary search for a contact. Returns NULL if not found. */
const ptscd_contact_t *ptscd_p2_find_contact(const ptscd_p2_t *p2, uint8_t kind, uint64_t id);

/*******************************
 * Helpers
 *******************************/

#define PTSCD_CRC_INIT  0xFFFFFFFFu

/**
 * CRC-32/ISO-HDLC. Start with PTSCD_CRC_INIT, finish with ptscd_crc32_final().
 * ptscd_crc32_update() is a weak symbol and can be replaced by a faster implementation.
 */
uint32_t ptscd_crc32_update(uint32_t crc, const void *data, size_t len);
static inline uint32_t ptscd_crc32_final(uint32_t crc) { return crc ^ 0xFFFFFFFFu; }
uint32_t ptscd_crc32(const void *data, size_t len);

/** 48-bit little-endian ID access (CONT) */
uint64_t ptscd_id48_get(const uint8_t id[6]);
void ptscd_id48_set(uint8_t id[6], uint64_t value);

/** 24-bit little-endian field access (DMR TG, TETRA ISSI/GSSI, POCSAG RIC, dPMR) */
uint32_t ptscd_u24_get(const uint8_t v[3]);
void ptscd_u24_set(uint8_t v[3], uint32_t value);

/** Tone tables */
extern const uint16_t ptscd_ctcss_dhz[PTSCD_TONE_CTCSS_COUNT];  /**< Tenths of Hz */
extern const uint16_t ptscd_dcs_codes[PTSCD_TONE_DCS_COUNT];    /**< Code value written in octal, e.g. 0023 */

/** Tone ID for a CTCSS tone in tenths of Hz, or PTSCD_TONE_NONE if not in the table. */
uint8_t ptscd_tone_ctcss(uint16_t dhz);
/** Tone ID for a DCS code (e.g. 0023), or PTSCD_TONE_NONE if not in the table. */
uint8_t ptscd_tone_dcs(uint16_t code);

/**
 * Encode an M17 address exactly like libm17's encode_callsign_value(), storing the
 * 48-bit value little-endian (as in DST and CONT IDs). Returns 0, or -EINVAL if
 * the string is longer than 9 characters.
 */
int ptscd_m17_encode(const char *callsign, uint8_t dst[6]);

#endif /* __PTSCD_H__ */
