#include "ptscd.h"

#include <errno.h>
#include <string.h>

#include "littlefs/lfs.h"

/*******************************
 * Layout checks
 *******************************/

_Static_assert(sizeof(ptscd_per_mode_t) == 9,  "per-mode data must be 9 bytes");
_Static_assert(sizeof(ptscd_meta_t)     == 52, "META without CRC must be 52 bytes");
_Static_assert(sizeof(ptscd_channel_t)  == 32, "CDAT entry must be 32 bytes");
_Static_assert(sizeof(ptscd_name_t)     == 32, "NAME entry must be 32 bytes");
_Static_assert(sizeof(ptscd_key_t)      == 36, "KEYS entry must be 36 bytes");
_Static_assert(sizeof(ptscd_dial_t)     == 8,  "DIAL entry must be 8 bytes");
_Static_assert(sizeof(ptscd_contact_t)  == 12, "CONT entry must be 12 bytes");
_Static_assert(sizeof(ptscd_zone_t)     == 8,  "ZONE entry must be 8 bytes");
_Static_assert(sizeof(ptscd_member_t)   == 2,  "ZONE member must be 2 bytes");

/*******************************
 * Chunk descriptors
 *******************************/

typedef struct
{
    const char *file;       /**< Part 1 file name */
    const char *tag;        /**< 4-character tag, NULL for mandatory chunks */
    uint8_t hdr;            /**< Bytes before the first entry */
    uint8_t entry;          /**< Entry size */
    uint8_t count_size;     /**< Size of the entry count field */
    uint16_t max;           /**< Maximum number of entries */
} chunk_desc_t;

static const chunk_desc_t desc[PTSCD_CHUNK_COUNT] =
{
    [PTSCD_CDAT] = { "cdat.bin", NULL,   4,  32, 2, 0xFFFF },
    [PTSCD_NAME] = { "name.bin", NULL,   4,  32, 2, 0xFFFF },
    [PTSCD_KEYS] = { "keys.bin", "KEYS", 12, 36, 1, 0xFF   },
    [PTSCD_DIAL] = { "dial.bin", "DIAL", 12, 8,  2, 0xFFFF },
    [PTSCD_CONT] = { "cont.bin", "CONT", 12, 12, 2, 0xFFFF },
    [PTSCD_ZONE] = { "zone.bin", "ZONE", 12, 8,  2, 0xFFFF },
};

#define META_FILE       "meta.bin"
#define META_FILE_SIZE  (PTSCD_MAGIC_LEN + sizeof(ptscd_meta_t) + 4)
#define CRC_SIZE        4u
#define IO_BUF_SIZE     64u     /**< Small, MCU-like I/O buffer */

/*******************************
 * Internal helpers
 *******************************/

static int lfs_to_errno(int lfs_err)
{
    switch(lfs_err)
    {
        case LFS_ERR_OK:            return 0;
        case LFS_ERR_IO:            return -EIO;
        case LFS_ERR_CORRUPT:       return -EIO;
        case LFS_ERR_NOENT:         return -ENOENT;
        case LFS_ERR_EXIST:         return -EEXIST;
        case LFS_ERR_NOTDIR:        return -ENOTDIR;
        case LFS_ERR_ISDIR:         return -EISDIR;
        case LFS_ERR_NOTEMPTY:      return -ENOTEMPTY;
        case LFS_ERR_BADF:          return -EBADF;
        case LFS_ERR_FBIG:          return -EFBIG;
        case LFS_ERR_INVAL:         return -EINVAL;
        case LFS_ERR_NOSPC:         return -ENOSPC;
        case LFS_ERR_NOMEM:         return -ENOMEM;
        case LFS_ERR_NOATTR:        return -ENODATA;
        case LFS_ERR_NAMETOOLONG:   return -ENAMETOOLONG;
        default:                    return (lfs_err < 0) ? -EIO : 0;
    }
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/** Read exactly len bytes at off */
static int f_read(lfs_t *lfs, lfs_file_t *f, lfs_off_t off, void *buf, lfs_size_t len)
{
    lfs_soff_t pos = lfs_file_seek(lfs, f, (lfs_soff_t)off, LFS_SEEK_SET);
    if(pos < 0)
        return lfs_to_errno((int)pos);
    lfs_ssize_t n = lfs_file_read(lfs, f, buf, len);
    if(n < 0)
        return lfs_to_errno((int)n);
    return ((lfs_size_t)n == len) ? 0 : -EBADMSG;
}

/** Write exactly len bytes at off */
static int f_write(lfs_t *lfs, lfs_file_t *f, lfs_off_t off, const void *buf, lfs_size_t len)
{
    lfs_soff_t pos = lfs_file_seek(lfs, f, (lfs_soff_t)off, LFS_SEEK_SET);
    if(pos < 0)
        return lfs_to_errno((int)pos);
    lfs_ssize_t n = lfs_file_write(lfs, f, buf, len);
    if(n < 0)
        return lfs_to_errno((int)n);
    return ((lfs_size_t)n == len) ? 0 : -EIO;
}

/** CRC of the first len bytes of an open file, read in small pieces */
static int f_crc(lfs_t *lfs, lfs_file_t *f, lfs_size_t len, uint32_t *crc)
{
    uint8_t buf[IO_BUF_SIZE];
    uint32_t c = PTSCD_CRC_INIT;

    for(lfs_size_t off = 0; off < len; )
    {
        lfs_size_t n = (len - off > IO_BUF_SIZE) ? IO_BUF_SIZE : (len - off);
        int err = f_read(lfs, f, off, buf, n);
        if(err)
            return err;
        c = ptscd_crc32_update(c, buf, n);
        off += n;
    }

    *crc = ptscd_crc32_final(c);
    return 0;
}

/** Recompute and store the CRC of a file whose total size (CRC included) is size */
static int f_refresh_crc(lfs_t *lfs, lfs_file_t *f, lfs_size_t size)
{
    uint32_t crc;
    int err = f_crc(lfs, f, size - CRC_SIZE, &crc);
    if(err)
        return err;

    uint8_t b[CRC_SIZE];
    wr32(b, crc);
    return f_write(lfs, f, size - CRC_SIZE, b, CRC_SIZE);
}

static lfs_size_t zone_size(uint16_t num_zones, uint16_t num_members)
{
    return desc[PTSCD_ZONE].hdr + (lfs_size_t)num_zones * sizeof(ptscd_zone_t)
         + (lfs_size_t)num_members * 2u + ((num_members & 1u) ? 2u : 0u) + CRC_SIZE;
}

static lfs_size_t chunk_size(ptscd_chunk_e chunk, uint16_t count, uint16_t members)
{
    if(chunk == PTSCD_ZONE)
        return zone_size(count, members);
    return desc[chunk].hdr + (lfs_size_t)count * desc[chunk].entry + CRC_SIZE;
}

/** Parse a chunk header. members is only used for ZONE. */
static int parse_header(ptscd_chunk_e chunk, const uint8_t *hdr, uint16_t *count, uint16_t *members)
{
    const chunk_desc_t *d = &desc[chunk];
    uint8_t coff = (d->tag != NULL) ? 8 : 0;

    if(d->tag != NULL && memcmp(hdr, d->tag, 4) != 0)
        return -EBADMSG;

    *count = (d->count_size == 1) ? hdr[coff] : rd16(&hdr[coff]);
    if(members != NULL)
        *members = (chunk == PTSCD_ZONE) ? rd16(&hdr[10]) : 0;

    if(d->tag != NULL && rd32(&hdr[4]) != chunk_size(chunk, *count, (chunk == PTSCD_ZONE) ? rd16(&hdr[10]) : 0))
        return -EBADMSG;

    return 0;
}

/** Build a chunk header */
static void build_header(ptscd_chunk_e chunk, uint8_t *hdr, uint16_t count, uint16_t members)
{
    const chunk_desc_t *d = &desc[chunk];
    uint8_t coff = (d->tag != NULL) ? 8 : 0;

    memset(hdr, 0, d->hdr);
    if(d->tag != NULL)
    {
        memcpy(hdr, d->tag, 4);
        wr32(&hdr[4], chunk_size(chunk, count, members));
    }
    if(d->count_size == 1)
        hdr[coff] = (uint8_t)count;
    else
        wr16(&hdr[coff], count);
    if(chunk == PTSCD_ZONE)
        wr16(&hdr[10], members);
}

/** Write an empty chunk file */
static int write_empty(lfs_t *lfs, ptscd_chunk_e chunk)
{
    uint8_t buf[16];
    uint8_t hdr = desc[chunk].hdr;

    build_header(chunk, buf, 0, 0);
    wr32(&buf[hdr], ptscd_crc32(buf, hdr));

    lfs_file_t f;
    int err = lfs_file_open(lfs, &f, desc[chunk].file, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if(err)
        return lfs_to_errno(err);
    err = f_write(lfs, &f, 0, buf, hdr + CRC_SIZE);
    int cerr = lfs_file_close(lfs, &f);
    return err ? err : lfs_to_errno(cerr);
}

/** Open a chunk file and read its header */
static int open_chunk(ptscd_t *p, ptscd_chunk_e chunk, lfs_file_t *f, int flags,
                      uint16_t *count, uint16_t *members)
{
    uint8_t hdr[16];

    int err = lfs_file_open(p->lfs, f, desc[chunk].file, flags);
    if(err)
        return lfs_to_errno(err);

    err = f_read(p->lfs, f, 0, hdr, desc[chunk].hdr);
    if(!err)
        err = parse_header(chunk, hdr, count, members);
    if(err)
        lfs_file_close(p->lfs, f);

    return err;
}

/** Check one chunk file: header, size and CRC */
static int check_chunk(ptscd_t *p, ptscd_chunk_e chunk)
{
    lfs_file_t f;
    uint16_t count, members;

    int err = open_chunk(p, chunk, &f, LFS_O_RDONLY, &count, &members);
    if(err)
        return err;

    lfs_size_t size = chunk_size(chunk, count, members);
    lfs_soff_t actual = lfs_file_size(p->lfs, &f);
    if(actual < 0 || (lfs_size_t)actual != size)
        err = -EBADMSG;

    uint32_t crc;
    uint8_t b[CRC_SIZE];
    if(!err)
        err = f_crc(p->lfs, &f, size - CRC_SIZE, &crc);
    if(!err)
        err = f_read(p->lfs, &f, size - CRC_SIZE, b, CRC_SIZE);
    if(!err && rd32(b) != crc)
        err = -EBADMSG;

    lfs_file_close(p->lfs, &f);
    return err;
}

static bool all_bytes(const void *data, size_t len, uint8_t value)
{
    const uint8_t *b = data;
    for(size_t i = 0; i < len; i++)
        if(b[i] != value)
            return false;
    return true;
}

/** Is entry deleted? (Part 1 rules) */
static bool is_deleted(ptscd_chunk_e chunk, const void *entry)
{
    switch(chunk)
    {
        case PTSCD_CDAT: return (((const ptscd_channel_t *)entry)->flags & PTSCD_FLAG_ACTIVE) == 0;
        case PTSCD_NAME: return all_bytes(entry, sizeof(ptscd_name_t), 0x00);
        case PTSCD_ZONE: return false;
        default:         return all_bytes(entry, desc[chunk].entry, 0xFF);
    }
}

/** Location of the EncrKey field of a channel, or NULL if its mode has none */
static uint8_t *encr_key_field(ptscd_channel_t *ch)
{
    switch(ch->mode)
    {
        case PTSCD_MODE_FM:    return &ch->per_mode.fm.encr_key;
        case PTSCD_MODE_DMR:   return &ch->per_mode.dmr.encr_key;
        case PTSCD_MODE_P25:   return &ch->per_mode.p25.encr_key;
        case PTSCD_MODE_NXDN:  return &ch->per_mode.nxdn.encr_key;
        case PTSCD_MODE_TETRA: return &ch->per_mode.tetra.encr_key;
        case PTSCD_MODE_DPMR:  return &ch->per_mode.dpmr.encr_key;
        case PTSCD_MODE_M17:   return &ch->per_mode.m17.encr_key;
        default:               return NULL;
    }
}

/** Can a DIAL entry use a contact of this kind on a channel of this mode? */
static bool dial_kind_ok(uint8_t mode, uint8_t kind)
{
    switch(mode)
    {
        case PTSCD_MODE_DMR:   return kind == PTSCD_KIND_DMR_TG || kind == PTSCD_KIND_DMR_PRIVATE;
        case PTSCD_MODE_M17:   return kind == PTSCD_KIND_M17_STATION || kind == PTSCD_KIND_M17_REFL;
        case PTSCD_MODE_TETRA: return kind == PTSCD_KIND_TETRA_GSSI;
        case PTSCD_MODE_P25:   return kind == PTSCD_KIND_P25_TG;
        case PTSCD_MODE_NXDN:  return kind == PTSCD_KIND_NXDN_TG;
        case PTSCD_MODE_DPMR:  return kind == PTSCD_KIND_DPMR_ID;
        default:               return false;
    }
}

static bool tone_ok(uint8_t id)
{
    return id == PTSCD_TONE_NONE
        || (id >= PTSCD_TONE_CTCSS_FIRST && id < PTSCD_TONE_CTCSS_FIRST + PTSCD_TONE_CTCSS_COUNT)
        || (id >= PTSCD_TONE_DCS_FIRST && id < PTSCD_TONE_DCS_FIRST + PTSCD_TONE_DCS_COUNT);
}

/** Sort key of a contact: (Kind, ID) as one integer */
static uint64_t contact_key(uint8_t kind, uint64_t id)
{
    return ((uint64_t)kind << 48) | (id & 0xFFFFFFFFFFFFull);
}

/*******************************
 * Part 1 API
 *******************************/

int ptscd_create(ptscd_t *ptscd, lfs_t *lfs, const ptscd_meta_t *meta)
{
    if(ptscd == NULL || lfs == NULL || meta == NULL)
        return -EINVAL;

    ptscd->lfs = lfs;
    ptscd->meta = *meta;

    /* meta.bin: MAGIC, then the META chunk; the CRC does not cover MAGIC */
    uint8_t buf[META_FILE_SIZE];
    memcpy(buf, PTSCD_MAGIC_P1, PTSCD_MAGIC_LEN);
    memcpy(buf + PTSCD_MAGIC_LEN, meta, sizeof(ptscd_meta_t));
    wr32(buf + PTSCD_MAGIC_LEN + sizeof(ptscd_meta_t), ptscd_crc32(meta, sizeof(ptscd_meta_t)));

    lfs_file_t f;
    int err = lfs_file_open(lfs, &f, META_FILE, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if(err)
        return lfs_to_errno(err);
    err = f_write(lfs, &f, 0, buf, sizeof(buf));
    int cerr = lfs_file_close(lfs, &f);
    if(err || cerr)
        return err ? err : lfs_to_errno(cerr);

    /* Mandatory chunks start empty, optional ones are absent */
    if((err = write_empty(lfs, PTSCD_CDAT)) != 0)
        return err;
    if((err = write_empty(lfs, PTSCD_NAME)) != 0)
        return err;

    for(int c = PTSCD_KEYS; c < PTSCD_CHUNK_COUNT; c++)
    {
        err = lfs_remove(lfs, desc[c].file);
        if(err && err != LFS_ERR_NOENT)
            return lfs_to_errno(err);
    }

    return 0;
}

int ptscd_open(ptscd_t *ptscd, lfs_t *lfs)
{
    if(ptscd == NULL || lfs == NULL)
        return -EINVAL;

    ptscd->lfs = lfs;

    /* meta.bin */
    uint8_t buf[META_FILE_SIZE];
    lfs_file_t f;
    int err = lfs_file_open(lfs, &f, META_FILE, LFS_O_RDONLY);
    if(err)
        return lfs_to_errno(err);

    lfs_soff_t size = lfs_file_size(lfs, &f);
    err = (size == (lfs_soff_t)sizeof(buf)) ? f_read(lfs, &f, 0, buf, sizeof(buf)) : -EBADMSG;
    lfs_file_close(lfs, &f);
    if(err)
        return err;

    if(memcmp(buf, PTSCD_MAGIC_P1, PTSCD_MAGIC_LEN) != 0)
        return -EBADMSG;
    if(ptscd_crc32(buf + PTSCD_MAGIC_LEN, sizeof(ptscd_meta_t)) != rd32(buf + PTSCD_MAGIC_LEN + sizeof(ptscd_meta_t)))
        return -EBADMSG;
    memcpy(&ptscd->meta, buf + PTSCD_MAGIC_LEN, sizeof(ptscd_meta_t));

    /* Chunk files */
    for(int c = 0; c < PTSCD_CHUNK_COUNT; c++)
    {
        err = check_chunk(ptscd, (ptscd_chunk_e)c);
        if(err == -ENOENT && desc[c].tag != NULL)
            continue;   /* optional chunk not used */
        if(err)
            return (err == -ENOENT) ? -EBADMSG : err;
    }

    return 0;
}

int ptscd_count(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t *count)
{
    if(ptscd == NULL || chunk >= PTSCD_CHUNK_COUNT || count == NULL)
        return -EINVAL;

    lfs_file_t f;
    int err = open_chunk(ptscd, chunk, &f, LFS_O_RDONLY, count, NULL);
    if(err == -ENOENT && desc[chunk].tag != NULL)
    {
        *count = 0;
        return 0;
    }
    if(err)
        return err;

    lfs_file_close(ptscd->lfs, &f);
    return 0;
}

int ptscd_get(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t idx, void *entry)
{
    if(ptscd == NULL || chunk >= PTSCD_CHUNK_COUNT || entry == NULL)
        return -EINVAL;

    lfs_file_t f;
    uint16_t count;
    int err = open_chunk(ptscd, chunk, &f, LFS_O_RDONLY, &count, NULL);
    if(err)
        return err;

    if(idx >= count)
        err = -ENOENT;
    else
        err = f_read(ptscd->lfs, &f, desc[chunk].hdr + (lfs_off_t)idx * desc[chunk].entry, entry, desc[chunk].entry);

    lfs_file_close(ptscd->lfs, &f);
    return err;
}

int ptscd_add(ptscd_t *ptscd, ptscd_chunk_e chunk, const void *entry, uint16_t *idx)
{
    if(ptscd == NULL || chunk >= PTSCD_CHUNK_COUNT || chunk == PTSCD_ZONE || entry == NULL)
        return -EINVAL;

    const chunk_desc_t *d = &desc[chunk];
    lfs_file_t f;
    uint16_t count;

    int err = open_chunk(ptscd, chunk, &f, LFS_O_RDWR, &count, NULL);
    if(err == -ENOENT && d->tag != NULL)
    {
        /* First entry of an optional chunk: create its file */
        err = write_empty(ptscd->lfs, chunk);
        if(!err)
            err = open_chunk(ptscd, chunk, &f, LFS_O_RDWR, &count, NULL);
    }
    if(err)
        return err;

    if(count >= d->max)
    {
        lfs_file_close(ptscd->lfs, &f);
        return -ENOSPC;
    }

    /* The new entry overwrites the old CRC; then update the header and the CRC */
    uint8_t hdr[16];
    err = f_write(ptscd->lfs, &f, d->hdr + (lfs_off_t)count * d->entry, entry, d->entry);
    if(!err)
    {
        build_header(chunk, hdr, (uint16_t)(count + 1), 0);
        err = f_write(ptscd->lfs, &f, 0, hdr, d->hdr);
    }
    if(!err)
        err = f_refresh_crc(ptscd->lfs, &f, chunk_size(chunk, (uint16_t)(count + 1), 0));

    int cerr = lfs_file_close(ptscd->lfs, &f);
    if(err || cerr)
        return err ? err : lfs_to_errno(cerr);

    if(idx != NULL)
        *idx = count;
    return 0;
}

int ptscd_set(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t idx, const void *entry)
{
    if(ptscd == NULL || chunk >= PTSCD_CHUNK_COUNT || chunk == PTSCD_ZONE || entry == NULL)
        return -EINVAL;

    const chunk_desc_t *d = &desc[chunk];
    lfs_file_t f;
    uint16_t count;

    int err = open_chunk(ptscd, chunk, &f, LFS_O_RDWR, &count, NULL);
    if(err)
        return err;

    if(idx >= count)
        err = -ENOENT;
    if(!err)
        err = f_write(ptscd->lfs, &f, d->hdr + (lfs_off_t)idx * d->entry, entry, d->entry);
    if(!err)
        err = f_refresh_crc(ptscd->lfs, &f, chunk_size(chunk, count, 0));

    int cerr = lfs_file_close(ptscd->lfs, &f);
    return err ? err : lfs_to_errno(cerr);
}

int ptscd_del(ptscd_t *ptscd, ptscd_chunk_e chunk, uint16_t idx)
{
    if(ptscd == NULL || chunk >= PTSCD_CHUNK_COUNT || chunk == PTSCD_ZONE)
        return -EINVAL;

    uint8_t entry[36];

    if(chunk == PTSCD_CDAT)
    {
        ptscd_channel_t ch;
        int err = ptscd_get(ptscd, chunk, idx, &ch);
        if(err)
            return err;
        ch.flags &= (uint16_t)~PTSCD_FLAG_ACTIVE;
        return ptscd_set(ptscd, chunk, idx, &ch);
    }

    memset(entry, (chunk == PTSCD_NAME) ? 0x00 : 0xFF, sizeof(entry));
    return ptscd_set(ptscd, chunk, idx, entry);
}

int ptscd_zone_write(ptscd_t *ptscd, const ptscd_zone_t *zones, uint16_t num_zones,
                     const uint16_t *members, uint16_t num_members)
{
    if(ptscd == NULL || (num_zones > 0 && zones == NULL) || (num_members > 0 && members == NULL))
        return -EINVAL;

    if(num_zones == 0)
    {
        int err = lfs_remove(ptscd->lfs, desc[PTSCD_ZONE].file);
        return (err == LFS_ERR_NOENT) ? 0 : lfs_to_errno(err);
    }

    for(uint16_t i = 0; i < num_zones; i++)
        if((uint32_t)zones[i].first_member + zones[i].member_count > num_members)
            return -EINVAL;

    /* Stream the whole file, computing the CRC along the way */
    lfs_file_t f;
    int err = lfs_file_open(ptscd->lfs, &f, desc[PTSCD_ZONE].file, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if(err)
        return lfs_to_errno(err);

    uint8_t hdr[16];
    uint8_t b[4] = { 0 };
    lfs_off_t off = 0;
    uint32_t crc = PTSCD_CRC_INIT;

    build_header(PTSCD_ZONE, hdr, num_zones, num_members);
    err = f_write(ptscd->lfs, &f, off, hdr, desc[PTSCD_ZONE].hdr);
    crc = ptscd_crc32_update(crc, hdr, desc[PTSCD_ZONE].hdr);
    off += desc[PTSCD_ZONE].hdr;

    for(uint16_t i = 0; !err && i < num_zones; i++)
    {
        err = f_write(ptscd->lfs, &f, off, &zones[i], sizeof(ptscd_zone_t));
        crc = ptscd_crc32_update(crc, &zones[i], sizeof(ptscd_zone_t));
        off += sizeof(ptscd_zone_t);
    }

    for(uint16_t i = 0; !err && i < num_members; i++)
    {
        wr16(b, members[i]);
        err = f_write(ptscd->lfs, &f, off, b, 2);
        crc = ptscd_crc32_update(crc, b, 2);
        off += 2;
    }

    if(!err && (num_members & 1u))
    {
        memset(b, 0, sizeof(b));
        err = f_write(ptscd->lfs, &f, off, b, 2);
        crc = ptscd_crc32_update(crc, b, 2);
        off += 2;
    }

    if(!err)
    {
        wr32(b, ptscd_crc32_final(crc));
        err = f_write(ptscd->lfs, &f, off, b, CRC_SIZE);
    }

    int cerr = lfs_file_close(ptscd->lfs, &f);
    return err ? err : lfs_to_errno(cerr);
}

int ptscd_zone_member(ptscd_t *ptscd, uint16_t idx, uint16_t *chan_ref)
{
    if(ptscd == NULL || chan_ref == NULL)
        return -EINVAL;

    lfs_file_t f;
    uint16_t num_zones, num_members;
    int err = open_chunk(ptscd, PTSCD_ZONE, &f, LFS_O_RDONLY, &num_zones, &num_members);
    if(err)
        return err;

    uint8_t b[2];
    if(idx >= num_members)
        err = -ENOENT;
    else
        err = f_read(ptscd->lfs, &f, desc[PTSCD_ZONE].hdr + (lfs_off_t)num_zones * sizeof(ptscd_zone_t) + (lfs_off_t)idx * 2u, b, 2);

    lfs_file_close(ptscd->lfs, &f);
    if(!err)
        *chan_ref = rd16(b);
    return err;
}

/*******************************
 * Part 1 to Part 2 conversion
 *******************************/

/** A whole Part 1 chunk loaded into RAM */
typedef struct
{
    uint8_t *data;          /**< Whole file */
    uint16_t count;
    uint16_t members;       /**< ZONE only */
    uint8_t *entries;       /**< First entry */
} loaded_t;

static int load_chunk(ptscd_t *p, ptscd_chunk_e chunk, loaded_t *l)
{
    memset(l, 0, sizeof(*l));

    lfs_file_t f;
    uint16_t count, members;
    int err = open_chunk(p, chunk, &f, LFS_O_RDONLY, &count, &members);
    if(err == -ENOENT && desc[chunk].tag != NULL)
        return 0;   /* absent optional chunk: empty */
    if(err)
        return err;

    lfs_size_t size = chunk_size(chunk, count, members);
    l->data = malloc(size);
    if(l->data == NULL)
        err = -ENOMEM;
    else
        err = f_read(p->lfs, &f, 0, l->data, size);
    lfs_file_close(p->lfs, &f);

    if(err)
    {
        free(l->data);
        l->data = NULL;
        return err;
    }

    l->count = count;
    l->members = members;
    l->entries = l->data + desc[chunk].hdr;
    return 0;
}

static uint16_t map16(const uint16_t *map, uint16_t n, uint16_t ref)
{
    return (ref == PTSCD_NO_REF16 || ref >= n) ? PTSCD_NO_REF16 : map[ref];
}

static uint8_t map8(const uint8_t *map, uint16_t n, uint8_t ref)
{
    return (ref == PTSCD_NO_REF8 || ref >= n) ? PTSCD_NO_REF8 : map[ref];
}

/** Old index to new index (or "no reference" if deleted) for a simple chunk */
static uint16_t *build_map(ptscd_chunk_e chunk, const loaded_t *l, uint16_t *kept)
{
    uint16_t *map = malloc(((size_t)l->count + 1) * sizeof(uint16_t));
    if(map == NULL)
        return NULL;

    uint16_t n = 0;
    for(uint16_t i = 0; i < l->count; i++)
        map[i] = is_deleted(chunk, l->entries + (size_t)i * desc[chunk].entry) ? PTSCD_NO_REF16 : n++;

    *kept = n;
    return map;
}

static const ptscd_contact_t *sort_base;   /* qsort() has no context argument */

static int cmp_contacts(const void *a, const void *b)
{
    uint16_t ia = *(const uint16_t *)a, ib = *(const uint16_t *)b;
    const ptscd_contact_t *ca = &sort_base[ia], *cb = &sort_base[ib];
    uint64_t ka = contact_key(ca->kind, ptscd_id48_get(ca->id));
    uint64_t kb = contact_key(cb->kind, ptscd_id48_get(cb->id));

    if(ka != kb)
        return (ka < kb) ? -1 : 1;
    return (ia < ib) ? -1 : (ia > ib);  /* stable */
}

/** Output buffer */
typedef struct
{
    uint8_t *buf;
    size_t off;
    size_t chunk_start;
} out_t;

static void out_put(out_t *o, const void *data, size_t len)
{
    memcpy(o->buf + o->off, data, len);
    o->off += len;
}

static void out_begin(out_t *o, ptscd_chunk_e chunk, uint16_t count, uint16_t members)
{
    uint8_t hdr[16];
    o->chunk_start = o->off;
    build_header(chunk, hdr, count, members);
    out_put(o, hdr, desc[chunk].hdr);
}

static void out_end(out_t *o)
{
    uint8_t b[4];
    wr32(b, ptscd_crc32(o->buf + o->chunk_start, o->off - o->chunk_start));
    out_put(o, b, 4);
}

int ptscd_export_p2(ptscd_t *ptscd, uint8_t **image, size_t *len)
{
    if(ptscd == NULL || image == NULL || len == NULL)
        return -EINVAL;

    loaded_t l[PTSCD_CHUNK_COUNT] = { 0 };
    uint16_t *ch_map = NULL, *name_map = NULL, *key_map16 = NULL, *cont_map = NULL;
    uint16_t *cont_order = NULL, *members = NULL;
    uint8_t key_map[256];
    uint16_t n_ch = 0, n_name = 0, n_key = 0, n_cont = 0, n_dial = 0, n_members = 0;
    int err = 0;

    for(int c = 0; c < PTSCD_CHUNK_COUNT && !err; c++)
        err = load_chunk(ptscd, (ptscd_chunk_e)c, &l[c]);
    if(err)
        goto out;

    /* Index maps for chunks that are referenced by others */
    ch_map    = build_map(PTSCD_CDAT, &l[PTSCD_CDAT], &n_ch);
    name_map  = build_map(PTSCD_NAME, &l[PTSCD_NAME], &n_name);
    key_map16 = build_map(PTSCD_KEYS, &l[PTSCD_KEYS], &n_key);
    cont_map  = malloc(((size_t)l[PTSCD_CONT].count + 1) * sizeof(uint16_t));
    cont_order = malloc(((size_t)l[PTSCD_CONT].count + 1) * sizeof(uint16_t));
    members   = malloc(((size_t)l[PTSCD_ZONE].members + 1) * sizeof(uint16_t));
    if(!ch_map || !name_map || !key_map16 || !cont_map || !cont_order || !members)
    {
        err = -ENOMEM;
        goto out;
    }

    for(uint16_t i = 0; i < l[PTSCD_KEYS].count; i++)
        key_map[i] = (uint8_t)key_map16[i];

    /* Contacts: keep the live ones, sorted by (Kind, ID) */
    const ptscd_contact_t *cont_in = (const ptscd_contact_t *)l[PTSCD_CONT].entries;
    for(uint16_t i = 0; i < l[PTSCD_CONT].count; i++)
    {
        cont_map[i] = PTSCD_NO_REF16;
        if(!is_deleted(PTSCD_CONT, &cont_in[i]))
            cont_order[n_cont++] = i;
    }
    sort_base = cont_in;
    qsort(cont_order, n_cont, sizeof(uint16_t), cmp_contacts);
    for(uint16_t i = 0; i < n_cont; i++)
        cont_map[cont_order[i]] = i;

    /* Dial entries survive only if their channel does */
    const ptscd_dial_t *dial_in = (const ptscd_dial_t *)l[PTSCD_DIAL].entries;
    for(uint16_t i = 0; i < l[PTSCD_DIAL].count; i++)
        if(!is_deleted(PTSCD_DIAL, &dial_in[i]) && map16(ch_map, l[PTSCD_CDAT].count, dial_in[i].chan_ref) != PTSCD_NO_REF16)
            n_dial++;

    /* Zone members pointing to deleted channels are removed */
    const ptscd_zone_t *zone_in = (const ptscd_zone_t *)l[PTSCD_ZONE].entries;
    const uint8_t *mem_in = l[PTSCD_ZONE].entries + (size_t)l[PTSCD_ZONE].count * sizeof(ptscd_zone_t);
    for(uint16_t z = 0; z < l[PTSCD_ZONE].count; z++)
        for(uint32_t m = zone_in[z].first_member; m < (uint32_t)zone_in[z].first_member + zone_in[z].member_count; m++)
            if(m < l[PTSCD_ZONE].members && map16(ch_map, l[PTSCD_CDAT].count, rd16(mem_in + m * 2)) != PTSCD_NO_REF16)
                n_members++;

    /* Size of the image */
    size_t size = PTSCD_MAGIC_LEN + sizeof(ptscd_meta_t) + CRC_SIZE
                + chunk_size(PTSCD_CDAT, n_ch, 0) + chunk_size(PTSCD_NAME, n_name, 0);
    if(n_key)                  size += chunk_size(PTSCD_KEYS, n_key, 0);
    if(n_dial)                 size += chunk_size(PTSCD_DIAL, n_dial, 0);
    if(n_cont)                 size += chunk_size(PTSCD_CONT, n_cont, 0);
    if(l[PTSCD_ZONE].count)    size += zone_size(l[PTSCD_ZONE].count, n_members);

    out_t o = { .buf = malloc(size), .off = 0 };
    if(o.buf == NULL)
    {
        err = -ENOMEM;
        goto out;
    }

    /* MAGIC, META */
    out_put(&o, PTSCD_MAGIC_P2, PTSCD_MAGIC_LEN);
    o.chunk_start = o.off;
    out_put(&o, &ptscd->meta, sizeof(ptscd_meta_t));
    out_end(&o);

    /* CDAT */
    out_begin(&o, PTSCD_CDAT, n_ch, 0);
    const ptscd_channel_t *ch_in = (const ptscd_channel_t *)l[PTSCD_CDAT].entries;
    for(uint16_t i = 0; i < l[PTSCD_CDAT].count; i++)
    {
        if(ch_map[i] == PTSCD_NO_REF16)
            continue;

        ptscd_channel_t ch = ch_in[i];
        ch.name_ref = map16(name_map, l[PTSCD_NAME].count, ch.name_ref);

        uint8_t *ek = encr_key_field(&ch);
        if(ek != NULL)
            *ek = map8(key_map, l[PTSCD_KEYS].count, *ek);
        if(ch.mode == PTSCD_MODE_M17)
            ch.per_mode.m17.sign_key = map8(key_map, l[PTSCD_KEYS].count, ch.per_mode.m17.sign_key);
        if(ch.mode == PTSCD_MODE_DSTAR)
        {
            ch.per_mode.dstar.ur_ref   = map16(name_map, l[PTSCD_NAME].count, ch.per_mode.dstar.ur_ref);
            ch.per_mode.dstar.rpt1_ref = map16(name_map, l[PTSCD_NAME].count, ch.per_mode.dstar.rpt1_ref);
            ch.per_mode.dstar.rpt2_ref = map16(name_map, l[PTSCD_NAME].count, ch.per_mode.dstar.rpt2_ref);
        }
        out_put(&o, &ch, sizeof(ch));
    }
    out_end(&o);

    /* NAME */
    out_begin(&o, PTSCD_NAME, n_name, 0);
    for(uint16_t i = 0; i < l[PTSCD_NAME].count; i++)
        if(name_map[i] != PTSCD_NO_REF16)
            out_put(&o, l[PTSCD_NAME].entries + (size_t)i * sizeof(ptscd_name_t), sizeof(ptscd_name_t));
    out_end(&o);

    /* KEYS */
    if(n_key)
    {
        out_begin(&o, PTSCD_KEYS, n_key, 0);
        for(uint16_t i = 0; i < l[PTSCD_KEYS].count; i++)
            if(key_map16[i] != PTSCD_NO_REF16)
                out_put(&o, l[PTSCD_KEYS].entries + (size_t)i * sizeof(ptscd_key_t), sizeof(ptscd_key_t));
        out_end(&o);
    }

    /* DIAL */
    if(n_dial)
    {
        out_begin(&o, PTSCD_DIAL, n_dial, 0);
        for(uint16_t i = 0; i < l[PTSCD_DIAL].count; i++)
        {
            ptscd_dial_t d = dial_in[i];
            if(is_deleted(PTSCD_DIAL, &d))
                continue;
            d.chan_ref = map16(ch_map, l[PTSCD_CDAT].count, d.chan_ref);
            if(d.chan_ref == PTSCD_NO_REF16)
                continue;
            d.name_ref = map16(name_map, l[PTSCD_NAME].count, d.name_ref);
            d.key_ref  = map8(key_map, l[PTSCD_KEYS].count, d.key_ref);
            d.cont_ref = map16(cont_map, l[PTSCD_CONT].count, d.cont_ref);
            out_put(&o, &d, sizeof(d));
        }
        out_end(&o);
    }

    /* CONT */
    if(n_cont)
    {
        out_begin(&o, PTSCD_CONT, n_cont, 0);
        for(uint16_t i = 0; i < n_cont; i++)
        {
            ptscd_contact_t c = cont_in[cont_order[i]];
            c.name_ref = map16(name_map, l[PTSCD_NAME].count, c.name_ref);
            out_put(&o, &c, sizeof(c));
        }
        out_end(&o);
    }

    /* ZONE: entries first, members after them */
    if(l[PTSCD_ZONE].count)
    {
        out_begin(&o, PTSCD_ZONE, l[PTSCD_ZONE].count, n_members);
        uint16_t next = 0;
        for(uint16_t z = 0; z < l[PTSCD_ZONE].count; z++)
        {
            ptscd_zone_t zone = zone_in[z];
            uint16_t first = next;
            for(uint32_t m = zone_in[z].first_member; m < (uint32_t)zone_in[z].first_member + zone_in[z].member_count; m++)
            {
                if(m >= l[PTSCD_ZONE].members)
                    break;
                uint16_t ref = map16(ch_map, l[PTSCD_CDAT].count, rd16(mem_in + m * 2));
                if(ref != PTSCD_NO_REF16)
                    members[next++] = ref;
            }
            zone.name_ref = map16(name_map, l[PTSCD_NAME].count, zone.name_ref);
            zone.first_member = first;
            zone.member_count = (uint16_t)(next - first);
            out_put(&o, &zone, sizeof(zone));
        }
        for(uint16_t m = 0; m < n_members; m++)
        {
            uint8_t b[2];
            wr16(b, members[m]);
            out_put(&o, b, 2);
        }
        if(n_members & 1u)
        {
            uint8_t pad[2] = { 0 };
            out_put(&o, pad, 2);
        }
        out_end(&o);
    }

    *image = o.buf;
    *len = o.off;

out:
    for(int c = 0; c < PTSCD_CHUNK_COUNT; c++)
        free(l[c].data);
    free(ch_map);
    free(name_map);
    free(key_map16);
    free(cont_map);
    free(cont_order);
    free(members);
    return err;
}

/*******************************
 * Part 2 reader
 *******************************/

#define FAIL(msg) do { if(why) *why = (msg); return -EBADMSG; } while(0)

int ptscd_p2_parse(const uint8_t *image, size_t len, ptscd_p2_t *p2, const char **why)
{
    if(image == NULL || p2 == NULL)
        return -EINVAL;

    memset(p2, 0, sizeof(*p2));
    if(why)
        *why = NULL;

    /* MAGIC and META */
    size_t off = PTSCD_MAGIC_LEN + sizeof(ptscd_meta_t) + CRC_SIZE;
    if(len < off)
        FAIL("image too short");
    if(memcmp(image, PTSCD_MAGIC_P2, PTSCD_MAGIC_LEN) != 0)
        FAIL("bad MAGIC");
    if(ptscd_crc32(image + PTSCD_MAGIC_LEN, sizeof(ptscd_meta_t)) != rd32(image + PTSCD_MAGIC_LEN + sizeof(ptscd_meta_t)))
        FAIL("META CRC mismatch");
    p2->meta = (const ptscd_meta_t *)(image + PTSCD_MAGIC_LEN);

    /* Mandatory chunks */
    for(int c = PTSCD_CDAT; c <= PTSCD_NAME; c++)
    {
        if(len - off < desc[c].hdr + CRC_SIZE)
            FAIL("truncated mandatory chunk");
        uint16_t count = rd16(image + off);
        size_t size = chunk_size((ptscd_chunk_e)c, count, 0);
        if(len - off < size)
            FAIL("truncated mandatory chunk");
        if(ptscd_crc32(image + off, size - CRC_SIZE) != rd32(image + off + size - CRC_SIZE))
            FAIL((c == PTSCD_CDAT) ? "CDAT CRC mismatch" : "NAME CRC mismatch");

        if(c == PTSCD_CDAT)
        {
            p2->channels = (const ptscd_channel_t *)(image + off + desc[c].hdr);
            p2->num_channels = count;
        }
        else
        {
            p2->names = (const ptscd_name_t *)(image + off + desc[c].hdr);
            p2->num_names = count;
        }
        off += size;
    }

    /* Tagged chunks */
    bool seen[PTSCD_CHUNK_COUNT] = { false };
    while(off < len)
    {
        if(len - off < 12)
            FAIL("trailing bytes after the last chunk");

        uint32_t size = rd32(image + off + 4);
        if(size < 12 || (size % 4) != 0 || size > len - off)
            FAIL("bad ChunkSize");
        if(ptscd_crc32(image + off, size - CRC_SIZE) != rd32(image + off + size - CRC_SIZE))
            FAIL("tagged chunk CRC mismatch");

        int c;
        for(c = PTSCD_KEYS; c < PTSCD_CHUNK_COUNT; c++)
            if(memcmp(image + off, desc[c].tag, 4) == 0)
                break;

        if(c < PTSCD_CHUNK_COUNT)
        {
            uint16_t count, members;
            if(seen[c])
                FAIL("chunk appears more than once");
            seen[c] = true;
            if(size < desc[c].hdr + CRC_SIZE || parse_header((ptscd_chunk_e)c, image + off, &count, &members) != 0)
                FAIL("tagged chunk size does not match its contents");

            const uint8_t *e = image + off + desc[c].hdr;
            switch(c)
            {
                case PTSCD_KEYS: p2->keys = (const ptscd_key_t *)e;         p2->num_keys = (uint8_t)count; break;
                case PTSCD_DIAL: p2->dials = (const ptscd_dial_t *)e;       p2->num_dials = count;         break;
                case PTSCD_CONT: p2->contacts = (const ptscd_contact_t *)e; p2->num_contacts = count;      break;
                case PTSCD_ZONE:
                    p2->zones = (const ptscd_zone_t *)e;
                    p2->num_zones = count;
                    p2->members = (const ptscd_member_t *)(e + (size_t)count * sizeof(ptscd_zone_t));
                    p2->num_members = members;
                    break;
            }
        }
        /* Unknown chunks are skipped */
        off += size;
    }

    /* References and contents */
    for(uint16_t i = 0; i < p2->num_channels; i++)
    {
        ptscd_channel_t ch = p2->channels[i];
        if(!(ch.flags & PTSCD_FLAG_ACTIVE))
            FAIL("Part 2 contains a deleted channel");
        if(ch.name_ref != PTSCD_NO_REF16 && ch.name_ref >= p2->num_names)
            FAIL("channel NameRef out of range");

        const uint8_t *ek = encr_key_field(&ch);
        if(ek != NULL && *ek != PTSCD_NO_REF8 && *ek >= p2->num_keys)
            FAIL("channel EncrKey out of range");
        if((ch.flags & PTSCD_FLAG_ENCRYPTED) && (ek == NULL || *ek == PTSCD_NO_REF8))
            FAIL("encrypted channel without a key");

        if(ch.mode == PTSCD_MODE_M17)
        {
            uint8_t sk = ch.per_mode.m17.sign_key;
            if(sk != PTSCD_NO_REF8 && sk >= p2->num_keys)
                FAIL("channel SignKey out of range");
            if((ch.flags & PTSCD_FLAG_SIGNED) && sk == PTSCD_NO_REF8)
                FAIL("signed channel without a key");
        }
        if(ch.mode == PTSCD_MODE_FM && (!tone_ok(ch.per_mode.fm.tone_rx) || !tone_ok(ch.per_mode.fm.tone_tx)))
            FAIL("invalid tone ID");
        if(ch.mode == PTSCD_MODE_DSTAR)
        {
            const uint16_t r[3] = { ch.per_mode.dstar.ur_ref, ch.per_mode.dstar.rpt1_ref, ch.per_mode.dstar.rpt2_ref };
            for(int k = 0; k < 3; k++)
                if(r[k] != PTSCD_NO_REF16 && r[k] >= p2->num_names)
                    FAIL("D-Star callsign reference out of range");
        }
    }

    for(uint16_t i = 0; i < p2->num_keys; i++)
        if(p2->keys[i].key_len < 1 || p2->keys[i].key_len > 32)
            FAIL("invalid KeyLen");

    for(uint16_t i = 0; i < p2->num_contacts; i++)
    {
        const ptscd_contact_t *c = &p2->contacts[i];
        if(c->name_ref != PTSCD_NO_REF16 && c->name_ref >= p2->num_names)
            FAIL("contact NameRef out of range");
        if(i > 0)
        {
            const ptscd_contact_t *p = &p2->contacts[i - 1];
            if(contact_key(p->kind, ptscd_id48_get(p->id)) > contact_key(c->kind, ptscd_id48_get(c->id)))
                FAIL("contacts are not sorted");
        }
    }

    for(uint16_t i = 0; i < p2->num_dials; i++)
    {
        const ptscd_dial_t *d = &p2->dials[i];
        if(d->chan_ref >= p2->num_channels)
            FAIL("dial ChanRef out of range");
        if(d->name_ref != PTSCD_NO_REF16 && d->name_ref >= p2->num_names)
            FAIL("dial NameRef out of range");

        ptscd_channel_t ch = p2->channels[d->chan_ref];
        if(d->key_ref != PTSCD_NO_REF8)
        {
            if(d->key_ref >= p2->num_keys)
                FAIL("dial KeyRef out of range");
            if(encr_key_field(&ch) == NULL)
                FAIL("dial KeyRef on a mode without EncrKey");
        }
        if(d->cont_ref != PTSCD_NO_REF16)
        {
            if(d->cont_ref >= p2->num_contacts)
                FAIL("dial ContRef out of range");
            if(!dial_kind_ok(ch.mode, p2->contacts[d->cont_ref].kind))
                FAIL("dial contact Kind does not match the channel mode");
        }
    }

    for(uint16_t i = 0; i < p2->num_zones; i++)
    {
        const ptscd_zone_t *z = &p2->zones[i];
        if(z->kind > PTSCD_ZONE_SCAN_LIST)
            FAIL("invalid zone Kind");
        if(z->name_ref != PTSCD_NO_REF16 && z->name_ref >= p2->num_names)
            FAIL("zone NameRef out of range");
        if((uint32_t)z->first_member + z->member_count > p2->num_members)
            FAIL("zone members out of range");
    }
    for(uint16_t i = 0; i < p2->num_members; i++)
        if(p2->members[i].chan_ref >= p2->num_channels)
            FAIL("zone member out of range");

    return 0;
}

const ptscd_contact_t *ptscd_p2_find_contact(const ptscd_p2_t *p2, uint8_t kind, uint64_t id)
{
    uint64_t key = contact_key(kind, id);
    size_t lo = 0, hi = p2->num_contacts;

    while(lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        const ptscd_contact_t *c = &p2->contacts[mid];
        uint64_t k = contact_key(c->kind, ptscd_id48_get(c->id));
        if(k == key)
            return c;
        if(k < key)
            lo = mid + 1;
        else
            hi = mid;
    }

    return NULL;
}

/*******************************
 * Helpers
 *******************************/

/*
 * Weak, so that a firmware (e.g. OpenRTX on STM32) can replace it with a
 * table-driven or hardware-assisted version.
 */
__attribute__((weak)) uint32_t ptscd_crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *b = data;

    /* Bitwise, reflected polynomial 0x04C11DB7 (0xEDB88320); no table to save flash */
    for(size_t i = 0; i < len; i++)
    {
        crc ^= b[i];
        for(int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }

    return crc;
}

uint32_t ptscd_crc32(const void *data, size_t len)
{
    return ptscd_crc32_final(ptscd_crc32_update(PTSCD_CRC_INIT, data, len));
}

uint64_t ptscd_id48_get(const uint8_t id[6])
{
    uint64_t v = 0;
    for(int i = 5; i >= 0; i--)
        v = (v << 8) | id[i];
    return v;
}

void ptscd_id48_set(uint8_t id[6], uint64_t value)
{
    for(int i = 0; i < 6; i++)
    {
        id[i] = (uint8_t)value;
        value >>= 8;
    }
}

uint32_t ptscd_u24_get(const uint8_t v[3])
{
    return (uint32_t)v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16);
}

void ptscd_u24_set(uint8_t v[3], uint32_t value)
{
    v[0] = (uint8_t)value;
    v[1] = (uint8_t)(value >> 8);
    v[2] = (uint8_t)(value >> 16);
}

const uint16_t ptscd_ctcss_dhz[] =
{
     670,  693,  719,  744,  770,  797,  825,  854,  885,  915,
     948,  974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273,
    1318, 1365, 1413, 1462, 1514, 1567, 1598, 1622, 1655, 1679,
    1713, 1738, 1773, 1799, 1835, 1862, 1899, 1928, 1966, 1995,
    2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503, 2541,
};
_Static_assert(sizeof(ptscd_ctcss_dhz) / sizeof(ptscd_ctcss_dhz[0]) == PTSCD_TONE_CTCSS_COUNT, "CTCSS table size");

const uint16_t ptscd_dcs_codes[] =
{
    0023, 0025, 0026, 0031, 0032, 0036, 0043, 0047, 0051, 0053, 0054, 0065, 0071,
    0072, 0073, 0074, 0114, 0115, 0116, 0122, 0125, 0131, 0132, 0134, 0143, 0145,
    0152, 0155, 0156, 0162, 0165, 0172, 0174, 0205, 0212, 0223, 0225, 0226, 0243,
    0244, 0245, 0246, 0251, 0252, 0255, 0261, 0263, 0265, 0266, 0271, 0274, 0306,
    0311, 0315, 0325, 0331, 0332, 0343, 0346, 0351, 0356, 0364, 0365, 0371, 0411,
    0412, 0413, 0423, 0431, 0432, 0445, 0446, 0452, 0454, 0455, 0462, 0464, 0465,
    0466, 0503, 0506, 0516, 0523, 0526, 0532, 0546, 0565, 0606, 0612, 0624, 0627,
    0631, 0632, 0654, 0662, 0664, 0703, 0712, 0723, 0731, 0732, 0734, 0743, 0754,
};
_Static_assert(sizeof(ptscd_dcs_codes) / sizeof(ptscd_dcs_codes[0]) == PTSCD_TONE_DCS_COUNT, "DCS table size");

uint8_t ptscd_tone_ctcss(uint16_t dhz)
{
    for(uint8_t i = 0; i < PTSCD_TONE_CTCSS_COUNT; i++)
        if(ptscd_ctcss_dhz[i] == dhz)
            return (uint8_t)(PTSCD_TONE_CTCSS_FIRST + i);
    return PTSCD_TONE_NONE;
}

uint8_t ptscd_tone_dcs(uint16_t code)
{
    for(uint8_t i = 0; i < PTSCD_TONE_DCS_COUNT; i++)
        if(ptscd_dcs_codes[i] == code)
            return (uint8_t)(PTSCD_TONE_DCS_FIRST + i);
    return PTSCD_TONE_NONE;
}

/*
 * Same rules and results as encode_callsign_value() in libm17:
 * - at most 9 characters, a leading '#' included,
 * - "@ALL" is the broadcast address 0xFFFFFFFFFFFF,
 * - a leading '#' moves the address to the hash space (40^9 is added),
 * - lowercase letters are accepted, any other invalid character encodes as a space,
 * - the first character is the least significant base-40 digit.
 */
int ptscd_m17_encode(const char *callsign, uint8_t dst[6])
{
    static const char charset[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/.";
    const uint64_t u40_9 = 262144000000000ull;  /* 40^9 */
    size_t len = strlen(callsign);
    size_t start = 0;
    uint64_t v = 0;

    if(len > 9)
        return -EINVAL;

    if(strcmp(callsign, "@ALL") == 0)
    {
        ptscd_id48_set(dst, 0xFFFFFFFFFFFFull);
        return 0;
    }

    if(callsign[0] == '#')
        start = 1;

    for(size_t i = len; i-- > start; )
    {
        char c = callsign[i];
        if(c >= 'a' && c <= 'z')
            c = (char)(c - ('a' - 'A'));

        uint8_t val = 0;
        for(uint8_t j = 1; j < 40; j++)
        {
            if(c == charset[j])
            {
                val = j;
                break;
            }
        }
        v = v * 40u + val;
    }

    if(start)
        v += u40_9;

    ptscd_id48_set(dst, v);
    return 0;
}
