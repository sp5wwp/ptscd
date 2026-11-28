/*
 * PTSCD simulator
 *
 * Builds a Part 1 codeplug on an emulated 16 MB flash (littlefs), edits it,
 * reports flash usage and wear, then exports and validates a Part 2 image.
 *
 * Usage: ./sim [number of generated channels, default 1000]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "littlefs/lfs.h"
#include "littlefs/bd/lfs_emubd.h"
#include "ptscd.h"

#define BLOCK_SIZE  4096
#define BLOCK_COUNT 4096    /* 16 MB, e.g. MD-UV3x0 */

#define CHECK(expr) do { int _e = (expr); if(_e) { fprintf(stderr, "%s:%d: %s failed: %d\n", __FILE__, __LINE__, #expr, _e); exit(1); } } while(0)

/*******************************
 * Flash statistics
 *******************************/

static lfs_emubd_sio_t last_read, last_prog, last_erase;

static void stats(const struct lfs_config *cfg, lfs_t *lfs, const char *label)
{
    lfs_emubd_sio_t r = lfs_emubd_readed(cfg);
    lfs_emubd_sio_t p = lfs_emubd_proged(cfg);
    lfs_emubd_sio_t e = lfs_emubd_erased(cfg);

    lfs_emubd_swear_t max_wear = 0;
    for(lfs_block_t b = 0; b < BLOCK_COUNT; b++)
    {
        lfs_emubd_swear_t w = lfs_emubd_wear(cfg, b);
        if(w > max_wear)
            max_wear = w;
    }

    lfs_ssize_t used = lfs_fs_size(lfs);

    printf("  [%s]\n", label);
    printf("    read %10" PRId64 " B, programmed %9" PRId64 " B, erased %9" PRId64 " B (%" PRId64 " blocks)\n",
           r - last_read, p - last_prog, e - last_erase, (e - last_erase) / BLOCK_SIZE);
    printf("    filesystem: %ld of %d blocks in use, highest erase count of any block: %ld\n",
           (long)used, BLOCK_COUNT, (long)max_wear);

    last_read = r;
    last_prog = p;
    last_erase = e;
}

/*******************************
 * Helpers
 *******************************/

static uint32_t rng_state = 12345;

static uint32_t rng(void)
{
    rng_state = rng_state * 1103515245u + 12345u;
    return rng_state >> 8;
}

static uint16_t add_name(ptscd_t *cp, const char *text)
{
    ptscd_name_t n;
    uint16_t idx;

    memset(&n, 0, sizeof(n));
    strncpy(n.name, text, sizeof(n.name));  /* zero-padded, no terminator if full */
    CHECK(ptscd_add(cp, PTSCD_NAME, &n, &idx));
    return idx;
}

static ptscd_channel_t new_channel(uint64_t rx, uint64_t tx, uint8_t mode, uint16_t name_ref)
{
    ptscd_channel_t ch;

    memset(&ch, 0, sizeof(ch));
    ch.freq_rx = rx;
    ch.freq_tx = tx;
    ch.rf_power = 4 * 37;   /* 37 dBm, 5 W */
    ch.mode = mode;
    ch.flags = PTSCD_FLAG_ACTIVE;
    ch.name_ref = name_ref;
    return ch;
}

static uint16_t add_channel(ptscd_t *cp, const ptscd_channel_t *ch)
{
    uint16_t idx;
    CHECK(ptscd_add(cp, PTSCD_CDAT, ch, &idx));
    return idx;
}

static uint16_t add_contact(ptscd_t *cp, uint8_t kind, uint64_t id, uint16_t name_ref)
{
    ptscd_contact_t c;
    uint16_t idx;

    memset(&c, 0, sizeof(c));
    c.kind = kind;
    ptscd_id48_set(c.id, id);
    c.name_ref = name_ref;
    CHECK(ptscd_add(cp, PTSCD_CONT, &c, &idx));
    return idx;
}

static void print_name(const ptscd_p2_t *p2, uint16_t ref)
{
    if(ref == PTSCD_NO_REF16)
        printf("%-12s", "(no name)");
    else
        printf("%-12.32s", p2->names[ref].name);
}

/*******************************
 * Simulation
 *******************************/

int main(int argc, char *argv[])
{
    int num_generated = (argc > 1) ? atoi(argv[1]) : 1000;
    if(num_generated < 0 || num_generated > 60000)
    {
        fprintf(stderr, "Number of generated channels must be between 0 and 60000.\n");
        return 1;
    }

    lfs_t lfs;
    lfs_emubd_t bd;

    const struct lfs_config cfg =
    {
        .context = &bd,
        .read = &lfs_emubd_read,
        .prog = &lfs_emubd_prog,
        .erase = &lfs_emubd_erase,
        .sync = &lfs_emubd_sync,

        .read_size = 1,
        .prog_size = 1,
        .block_size = BLOCK_SIZE,
        .block_count = BLOCK_COUNT,
        .block_cycles = 500,
        .cache_size = 256,
        .lookahead_size = 256,
    };

    const struct lfs_emubd_config emu_cfg =
    {
        .read_size = 1,
        .prog_size = 1,
        .erase_size = BLOCK_SIZE,
        .erase_count = BLOCK_COUNT,
        .erase_value = 0xFF,
        .erase_cycles = 100000,
        .badblock_behavior = LFS_EMUBD_BADBLOCK_READERROR,
        .power_cycles = 0,
        .disk_path = "./flash.bin",
    };

    CHECK(lfs_emubd_create(&cfg, &emu_cfg));
    CHECK(lfs_format(&lfs, &cfg));
    CHECK(lfs_mount(&lfs, &cfg));
    printf("Emulated flash: %d blocks of %d bytes, littlefs formatted and mounted\n\n", BLOCK_COUNT, BLOCK_SIZE);
    stats(&cfg, &lfs, "format");

    /* 1. Create an empty Part 1 codeplug */
    ptscd_t cp;
    ptscd_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    meta.created_at = 1795000000u;
    strncpy(meta.author, "PTSCD simulator", sizeof(meta.author));
    strncpy(meta.tool_version, "sim 1.0", sizeof(meta.tool_version));
    CHECK(ptscd_create(&cp, &lfs, &meta));
    printf("\n1. Created an empty Part 1 codeplug\n");
    stats(&cfg, &lfs, "create");

    /* 2. Hand-made entries, one per interesting mode */
    printf("\n2. Adding sample keys, contacts and channels\n");

    ptscd_key_t key;
    uint16_t aes_key, sig_key;
    memset(&key, 0, sizeof(key));
    key.algorithm = PTSCD_ALG_AES;
    key.key_len = 32;
    for(int i = 0; i < 32; i++)
        key.key[i] = (uint8_t)i;
    CHECK(ptscd_add(&cp, PTSCD_KEYS, &key, &aes_key));
    key.algorithm = PTSCD_ALG_ECDSA;
    for(int i = 0; i < 32; i++)
        key.key[i] = (uint8_t)(0xA0 + i);
    CHECK(ptscd_add(&cp, PTSCD_KEYS, &key, &sig_key));

    /* Added out of order on purpose: the export sorts them */
    uint16_t c_tg_pl   = add_contact(&cp, PTSCD_KIND_DMR_TG, 260, add_name(&cp, "Poland"));
    uint16_t c_tg_ww   = add_contact(&cp, PTSCD_KIND_DMR_TG, 91, add_name(&cp, "Worldwide"));
    uint8_t refl[6];
    CHECK(ptscd_m17_encode("M17-M17 A", refl));
    uint16_t c_refl    = add_contact(&cp, PTSCD_KIND_M17_REFL, ptscd_id48_get(refl), add_name(&cp, "M17-M17 A"));
    uint16_t c_deleted = add_contact(&cp, PTSCD_KIND_DMR_PRIVATE, 2600001, PTSCD_NO_REF16);
    (void)c_tg_ww;

    ptscd_channel_t ch;
    uint16_t ch_fm, ch_dcs, ch_bc, ch_dmr, ch_m17;

    ch = new_channel(145600000, 145000000, PTSCD_MODE_FM, add_name(&cp, "SR5WA"));
    ch.per_mode.fm.tone_rx = ch.per_mode.fm.tone_tx = ptscd_tone_ctcss(1188);
    ch.per_mode.fm.bw = PTSCD_BW_12K5;
    ch.per_mode.fm.encr_key = PTSCD_NO_REF8;
    ch_fm = add_channel(&cp, &ch);

    ch = new_channel(439100000, 431500000, PTSCD_MODE_FM, add_name(&cp, "DCS test"));
    ch.per_mode.fm.tone_rx = ch.per_mode.fm.tone_tx = ptscd_tone_dcs(0023);
    ch.per_mode.fm.tone_flags = PTSCD_TONE_RX_DCS_INV | PTSCD_TONE_TX_DCS_INV;
    ch.per_mode.fm.bw = PTSCD_BW_12K5;
    ch.per_mode.fm.encr_key = PTSCD_NO_REF8;
    ch_dcs = add_channel(&cp, &ch);

    ch = new_channel(98800000, 98800000, PTSCD_MODE_FM, add_name(&cp, "Broadcast"));
    ch.flags |= PTSCD_FLAG_INHIBIT_TX;
    ch.per_mode.fm.bw = PTSCD_BW_180K;
    ch.per_mode.fm.encr_key = PTSCD_NO_REF8;
    ch_bc = add_channel(&cp, &ch);

    ch = new_channel(438550000, 430950000, PTSCD_MODE_DMR, add_name(&cp, "DMR PL"));
    ch.per_mode.dmr.cc_ts = PTSCD_DMR_CCTS(1, 1, 0);
    ptscd_u24_set(ch.per_mode.dmr.tg, 260);
    ch.per_mode.dmr.encr_key = PTSCD_NO_REF8;
    ch_dmr = add_channel(&cp, &ch);

    ch = new_channel(433475000, 433475000, PTSCD_MODE_M17, add_name(&cp, "M17 secure"));
    ch.flags |= PTSCD_FLAG_ENCRYPTED | PTSCD_FLAG_SIGNED | PTSCD_FLAG_DIRECT;
    CHECK(ptscd_m17_encode("@ALL", ch.per_mode.m17.dst));
    CHECK(ptscd_id48_get(ch.per_mode.m17.dst) != 0xFFFFFFFFFFFFull);           /* broadcast */
    CHECK(ptscd_m17_encode("SP5WWP", ch.per_mode.m17.dst));
    ch.per_mode.m17.encr_key = (uint8_t)aes_key;
    ch.per_mode.m17.sign_key = (uint8_t)sig_key;
    ch_m17 = add_channel(&cp, &ch);

    ch = new_channel(10489550000ull, 2400050000ull, PTSCD_MODE_USB, add_name(&cp, "QO-100 NB"));
    ch.per_mode.ssb.bw = PTSCD_BW_2K7;
    add_channel(&cp, &ch);

    ch = new_channel(145375000, 144775000, PTSCD_MODE_DSTAR, add_name(&cp, "D-Star"));
    ch.per_mode.dstar.ur_ref = add_name(&cp, "CQCQCQ");
    ch.per_mode.dstar.rpt1_ref = add_name(&cp, "SR5WA  B");
    ch.per_mode.dstar.rpt2_ref = add_name(&cp, "SR5WA  G");
    add_channel(&cp, &ch);

    ch = new_channel(869525000, 869525000, PTSCD_MODE_LORA, add_name(&cp, "LoRa"));
    ch.per_mode.lora.sf = 7;
    ch.per_mode.lora.bw = PTSCD_BW_250K;
    ch.per_mode.lora.cr = 1;
    ch.per_mode.lora.sync_word = 0x2B;
    ch.per_mode.lora.preamble = 16;
    add_channel(&cp, &ch);

    /* Will be deleted: it is referenced by a zone and a dial entry */
    uint16_t ch_doomed = add_channel(&cp, &ch);

    stats(&cfg, &lfs, "sample entries");

    /* 3. Many generated FM channels, each with its own name */
    printf("\n3. Adding %d generated FM channels\n", num_generated);
    for(int i = 0; i < num_generated; i++)
    {
        char text[16];
        snprintf(text, sizeof(text), "GEN%05d", i);
        ch = new_channel(144000000ull + 12500ull * (uint64_t)(i % 320), 0, PTSCD_MODE_FM, add_name(&cp, text));
        ch.freq_tx = ch.freq_rx;
        ch.per_mode.fm.bw = PTSCD_BW_12K5;
        ch.per_mode.fm.encr_key = PTSCD_NO_REF8;
        add_channel(&cp, &ch);
    }
    stats(&cfg, &lfs, "generated channels");

    /* 4. Zones, scan list and dial entries */
    printf("\n4. Writing zones and dial entries\n");
    {
        const uint16_t members[] = { ch_fm, ch_dcs, ch_doomed, ch_dmr, ch_m17, ch_fm, ch_bc };
        ptscd_zone_t zones[2];
        memset(zones, 0, sizeof(zones));
        zones[0].name_ref = add_name(&cp, "Local");
        zones[0].kind = PTSCD_ZONE_ZONE;
        zones[0].first_member = 0;
        zones[0].member_count = 5;
        zones[1].name_ref = add_name(&cp, "Scan FM");
        zones[1].kind = PTSCD_ZONE_SCAN_LIST;
        zones[1].first_member = 5;
        zones[1].member_count = 2;
        CHECK(ptscd_zone_write(&cp, zones, 2, members, 7));

        ptscd_dial_t d;
        d.name_ref = add_name(&cp, "TG 260 via DMR PL");
        d.chan_ref = ch_dmr;
        d.key_ref = PTSCD_NO_REF8;
        d.pad = 0;
        d.cont_ref = c_tg_pl;
        CHECK(ptscd_add(&cp, PTSCD_DIAL, &d, NULL));

        d.name_ref = add_name(&cp, "Reflector A");
        d.chan_ref = ch_m17;
        d.key_ref = (uint8_t)aes_key;
        d.cont_ref = c_refl;
        CHECK(ptscd_add(&cp, PTSCD_DIAL, &d, NULL));

        d.name_ref = PTSCD_NO_REF16;
        d.chan_ref = ch_doomed;     /* dropped by the export */
        d.key_ref = PTSCD_NO_REF8;
        d.cont_ref = PTSCD_NO_REF16;
        CHECK(ptscd_add(&cp, PTSCD_DIAL, &d, NULL));
    }
    stats(&cfg, &lfs, "zones and dial entries");

    /* 5. Edits in place: what a user does on the radio */
    uint16_t num_ch;
    CHECK(ptscd_count(&cp, PTSCD_CDAT, &num_ch));
    printf("\n5. Editing 100 random channels in place, deleting 1 channel and 1 contact\n");
    for(int i = 0; i < 100; i++)
    {
        uint16_t idx = (uint16_t)(rng() % num_ch);
        CHECK(ptscd_get(&cp, PTSCD_CDAT, idx, &ch));
        ch.flags ^= PTSCD_FLAG_SKIP_SCAN;
        CHECK(ptscd_set(&cp, PTSCD_CDAT, idx, &ch));
    }
    CHECK(ptscd_del(&cp, PTSCD_CDAT, ch_doomed));
    CHECK(ptscd_del(&cp, PTSCD_CONT, c_deleted));
    stats(&cfg, &lfs, "edits");

    /* 6. Remount and reopen: checks MAGIC, sizes and every CRC */
    CHECK(lfs_unmount(&lfs));
    CHECK(lfs_mount(&lfs, &cfg));
    CHECK(ptscd_open(&cp, &lfs));
    printf("\n6. Remounted, Part 1 codeplug reopened and verified (author: \"%.32s\")\n", cp.meta.author);
    stats(&cfg, &lfs, "open and verify");

    /* 7. Export to Part 2 */
    uint8_t *image;
    size_t image_len;
    CHECK(ptscd_export_p2(&cp, &image, &image_len));
    printf("\n7. Exported Part 2 image: %zu bytes\n", image_len);
    stats(&cfg, &lfs, "export");

    FILE *out = fopen("codeplug.p2", "wb");
    if(out != NULL)
    {
        fwrite(image, 1, image_len, out);
        fclose(out);
        printf("  written to codeplug.p2\n");
    }

    /* 8. Parse the image in place, as a radio would from memory-mapped flash */
    ptscd_p2_t p2;
    const char *why;
    int err = ptscd_p2_parse(image, image_len, &p2, &why);
    if(err)
    {
        fprintf(stderr, "Part 2 image is invalid: %s\n", why);
        return 1;
    }

    printf("\n8. Part 2 image is valid\n");
    printf("  channels %u, names %u, keys %u, dial %u, contacts %u, zones %u (%u members)\n",
           p2.num_channels, p2.num_names, p2.num_keys, p2.num_dials, p2.num_contacts, p2.num_zones, p2.num_members);

    printf("\n  First channels:\n");
    for(uint16_t i = 0; i < p2.num_channels && i < 10; i++)
    {
        const ptscd_channel_t *c = &p2.channels[i];
        printf("    %2u ", i);
        print_name(&p2, c->name_ref);
        printf(" RX %11" PRIu64 " Hz  TX %11" PRIu64 " Hz  mode 0x%02X  flags 0x%04X\n",
               c->freq_rx, c->freq_tx, c->mode, c->flags);
    }

    printf("\n  Contacts (sorted by Kind, ID):\n");
    for(uint16_t i = 0; i < p2.num_contacts; i++)
    {
        printf("    %u ", i);
        print_name(&p2, p2.contacts[i].name_ref);
        printf(" kind 0x%02X  ID %" PRIu64 "\n", p2.contacts[i].kind, ptscd_id48_get(p2.contacts[i].id));
    }

    printf("\n  Zones:\n");
    for(uint16_t z = 0; z < p2.num_zones; z++)
    {
        printf("    ");
        print_name(&p2, p2.zones[z].name_ref);
        printf(" %s:", p2.zones[z].kind == PTSCD_ZONE_SCAN_LIST ? "scan list" : "zone     ");
        for(uint16_t m = 0; m < p2.zones[z].member_count; m++)
            printf(" %u", p2.members[p2.zones[z].first_member + m].chan_ref);
        printf("\n");
    }

    printf("\n  Dial entries:\n");
    for(uint16_t i = 0; i < p2.num_dials; i++)
    {
        const ptscd_dial_t *d = &p2.dials[i];
        printf("    ");
        print_name(&p2, d->name_ref);
        printf(" channel %u, key %s, contact ", d->chan_ref, d->key_ref == PTSCD_NO_REF8 ? "-" : "override");
        if(d->cont_ref == PTSCD_NO_REF16)
            printf("-\n");
        else
            print_name(&p2, p2.contacts[d->cont_ref].name_ref), printf("\n");
    }

    const ptscd_contact_t *found = ptscd_p2_find_contact(&p2, PTSCD_KIND_DMR_TG, 260);
    printf("\n  Binary search for DMR TG 260: %s\n", found ? "found" : "NOT FOUND");
    if(found == NULL)
        return 1;
    if(ptscd_p2_find_contact(&p2, PTSCD_KIND_DMR_PRIVATE, 2600001) != NULL)
    {
        fprintf(stderr, "Deleted contact found in the Part 2 image\n");
        return 1;
    }

    /* 9. A single flipped bit must be detected */
    image[image_len / 2] ^= 0x01;
    err = ptscd_p2_parse(image, image_len, &p2, &why);
    printf("\n9. Image with one flipped bit: %s (%s)\n", err ? "rejected" : "ACCEPTED", err ? why : "-");
    free(image);
    if(!err)
        return 1;

    CHECK(lfs_unmount(&lfs));
    lfs_emubd_destroy(&cfg);
    printf("\nDone.\n");
    return 0;
}
