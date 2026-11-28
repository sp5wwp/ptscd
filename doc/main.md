# Portable, Transferable, Standardised Codeplug (PTSCD) proposal

## Parts
The standard has two parts that share the same chunk layouts described below.

*Part 2* is the exchange format. A Part 2 codeplug is a single, read-only image made of consecutive chunks.
It can be stored as a file or placed directly in (memory-mapped) storage. It is never modified on the device.

*Part 1* is the editable format, meant for devices that run a filesystem (e.g. littlefs).
Every chunk is stored as a separate file with exactly the same layout as in Part 2, CRC included.
The files are stored in the root directory of the filesystem and named after their chunk:
`meta.bin`, `cdat.bin`, `name.bin`, `keys.bin`, `dial.bin`, `cont.bin` and `zone.bin`.
Files of optional chunks are present only if the chunk is used.
`MAGIC` is stored at the beginning of `meta.bin` and reads `"PTSCD 1.0 p1"`.
It is not covered by the `META` chunk CRC, the same as in Part 2.
Part 1 editing rules:
  - Entries have fixed size and are modified in place.
  - A new entry is appended at the end of its chunk, and the entry count is incremented.
  - Exception: members of a zone must be consecutive, so `zone.bin` is rewritten as a whole
    whenever zone membership changes.
  - An entry is deleted by marking it, not by removing it, so that references stay valid:
    a channel by clearing its `active` flag, a name by zeroing it, any other entry by setting all of its bytes to `0xFF`.
  - After a file is modified, its CRC is recomputed.
  - The `CONT` chunk does not have to be sorted. Sorting is only required in Part 2.

A Part 1 codeplug is converted to Part 2 by concatenating the files in the chunk order given below,
dropping deleted entries, renumbering all references and recomputing all CRCs.
References to deleted entries become "no reference", with two exceptions:
zone members that point to deleted channels are removed from their zones,
and dial entries that point to deleted channels are deleted.
A Part 2 codeplug contains no deleted entries.

## Chunks
The default byte order is little-endian, unless specified otherwise.

#### Order
Chunks appear in the following order: `MAGIC`, `META`, `CDAT`, `NAME`, followed by
zero or more tagged, optional chunks (`KEYS`, `DIAL`, `CONT`, `ZONE`, and any future additions) in any order.
The mandatory chunks carry no tag and are located by their fixed position.
Each chunk type appears at most once.

#### Alignment
Every chunk is a multiple of 4 bytes long and every entry starts at a 4-byte aligned
offset relative to the start of the codeplug, so that the codeplug can be read directly
from memory-mapped storage on devices that do not support unaligned access.
64-bit fields are only guaranteed to be 4-byte aligned.

#### Data integrity
The CRC used is CRC-32/ISO-HDLC (as used by Ethernet, zlib, PNG): polynomial `0x04C11DB7`,
reflected input and output, initial value `0xFFFFFFFF`, final XOR `0xFFFFFFFF`.
The check value for the ASCII string `123456789` is `0xCBF43926`. The CRC is stored little-endian.
Data integrity of every chunk (except `MAGIC`, whose fixed content is validated by exact match)
is guaranteed by its own CRC.
The input to CRC is everything in a given chunk, except for the CRC field itself.
Any padding uses zero-valued bytes or bits.

#### Size
`ChunkSize` is a 4-byte field holding the byte count of the whole chunk, including its 4-character designator,
the `ChunkSize` field itself and the CRC.
This applies to tagged, optional chunks (`KEYS`, `DIAL`, `CONT`, `ZONE`, and any future additions).
Any future optional chunk type must begin with a 4-character tag followed by a 4-byte `ChunkSize` field,
so that parsers which do not recognize it can skip it safely.

#### References
All references to entries of other chunks (`NameRef`, `ChanRef`, `KeyRef`, `ContRef`, `EncrKey`, `SignKey`,
`MemberRef`, `URRef`, `RPT1Ref`, `RPT2Ref`)
are zero-based entry indices. The all-ones value (`0xFF` for 1-byte fields, `0xFFFF` for 2-byte fields)
means "no reference".

#### Text
All text fields are UTF-8 encoded and zero-padded to their full length.
A string that fills the field entirely is not null-terminated.

### MAGIC chunk (12 bytes)
  ```
  [ "PTSCD 1.0 p2" ]
  ```

### META chunk (56 bytes)
  ```
  META_CHUNK = [
    CreatedAt (4B, unsigned unix epoch),
    Author (32B, zero-padded),
    ToolVersion (16B, zero-padded),
    ChunkCRC (4B),
  ]
  ```

### CDAT chunk (**Channel DATa**, 32 bytes per entry)
Chunk structure:
  ```
  CDAT_CHUNK = [
    NumChannels (2B),
    Pad (2B),
    NumChannels * CHANNEL_DATA,
    ChunkCRC (4B),
  ]
  ```

The following structure is repeated for every channel entry:
  ```
  CHANNEL_DATA = [
    FreqRX (8B),
    FreqTX (8B),
    RFPower (1B),
    Mode (1B),
    Flags (2B),
    NameRef (2B),
    PerModeData (9B),
    Pad (1B),
  ]
  ```

Available modes:
| `Mode`   | Meaning                   |
|----------|---------------------------|
| 0x00     | FM                        |
| 0x01     | AM                        |
| 0x02     | LSB                       |
| 0x03     | USB                       |
| 0x04     | CW                        |
| 0x05     | RTTY                      |
| 0x06     | APRS                      |
| 0x07     | YSF                       |
| 0x08     | DMR                       |
| 0x09     | P25                       |
| 0x0A     | NXDN                      |
| 0x0B     | TETRA                     |
| 0x0C     | POCSAG                    |
| 0x0D     | dPMR                      |
| 0x0E     | D-Star                    |
| 0x0F     | LoRa                      |
| 0x10     | M17                       |
| 0x11     | FreeDV                    |
| 0xF0-0xFF| implementation-specific   |
| *other*  | *reserved*                |

Mode values `0xF0`-`0xFF` are reserved for custom, implementation-specific modes.
Codeplugs using them are not expected to be portable between implementations.

Services such as PMR446 or broadcast FM are not separate modes. They are described by
the underlying mode, frequency and bandwidth (e.g. broadcast FM is `FM` with `BW` = 5 and the `inhibit TX` flag set).

Per-mode data (always 9 bytes, unused space is zero-padded):
| Mode         | Structure (field sizes in bytes)                                   |
|--------------|--------------------------------------------------------------------|
| FM           | Tone_RX (1), Tone_TX (1), BW (1), ToneFlags (1), EncrKey (1)       |
| AM           | BW (1)                                                             |
| LSB/USB      | BW (1)                                                             |
| CW           | BW (1), Sideband (1)                                               |
| RTTY         | Baud (2), Shift (2), Reverse (1)                                   |
| APRS         | Modem (1)                                                          |
| YSF          | DGID_RX (1), DGID_TX (1), Type (1)                                 |
| DMR          | CC/TS (1), TG (3), EncrKey (1)                                     |
| P25          | NAC (2), TGID (2), EncrKey (1)                                     |
| NXDN         | RAN (1), TG (2), EncrKey (1)                                       |
| TETRA        | ISSI (3), GSSI (3), CallType (1), EncrKey (1)                      |
| POCSAG       | Baud (1), RIC (3)                                                  |
| dPMR         | ColourCode (3), ID (3), EncrKey (1)                                |
| D-Star       | URRef (2), RPT1Ref (2), RPT2Ref (2)                                |
| LoRa         | SF (1), BW (1), CR (1), SyncWord (1), Preamble (2)                 |
| M17          | CAN (1), DST base40 (6), EncrKey (1), SignKey (1)                  |
| FreeDV       | Submode (1), Sideband (1)                                          |

Note:
  - `BW` byte defines the channel width:

    | `BW`    | Width     | Typical use               |
    |---------|-----------|---------------------------|
    | 0       | 100 Hz    | CW                        |
    | 1       | 2.7 kHz   | SSB                       |
    | 2       | 6.25 kHz  | FM, AM                    |
    | 3       | 12.5 kHz  | FM, AM                    |
    | 4       | 25 kHz    | FM                        |
    | 5       | 180 kHz   | broadcast FM              |
    | 6       | 125 kHz   | LoRa                      |
    | 7       | 250 kHz   | LoRa                      |
    | 8       | 500 kHz   | LoRa                      |
    | *other* | *reserved*|                           |
  - `Tone_RX` and `Tone_TX` hold a tone ID from the tone table below. A value of 0 means that a particular tone is unused.
  - `ToneFlags`: bit 0 set inverts the RX DCS code, bit 1 set inverts the TX DCS code. Other bits are reserved.
  - `Sideband` (CW, FreeDV): 0: USB, 1: LSB.
  - `Baud` (RTTY) is the symbol rate in 0.01 Bd units (e.g. 4545 for 45.45 Bd). `Shift` is in Hz. `Reverse` set to 1 swaps mark and space.
  - `Modem` (APRS): 0: 1200 Bd AFSK, 1: 9600 Bd G3RUH.
  - `Type` (YSF): 0: DN, 1: VW.
  - The `CC/TS` field structure is `(Private<<5) | (CC<<1) | TS`, where `TS` = 0 selects timeslot 1 and `TS` = 1 selects timeslot 2,
    and `Private` = 1 makes `TG` a private call ID instead of a talkgroup.
  - `NAC` (P25) uses its 12 least significant bits. `RAN` (NXDN) uses its 6 least significant bits.
  - `CallType` is TETRA-specific.
  - `Baud` (POCSAG): 0: 512 Bd, 1: 1200 Bd, 2: 2400 Bd. `RIC` uses its 21 least significant bits.
  - `URRef`, `RPT1Ref` and `RPT2Ref` (D-Star) point to `NAME` chunk entries holding the callsigns.
  - `DST` (M17) holds the base-40 encoded address, as returned by libm17's `encode_callsign_value()`,
    stored as an unsigned 48-bit little-endian integer. This includes the broadcast address `@ALL` (`0xFFFFFFFFFFFF`)
    and `#` addresses. M17 contact IDs (`Kind` 0x02 and 0x03) use the same encoding, so a contact's `ID`
    can be copied to `DST` unchanged. Note that the Link Setup Frame carries the same value big-endian.
  - `SF` (LoRa) is the spreading factor (5 to 12). `CR` is the coding rate: 1: 4/5, 2: 4/6, 3: 4/7, 4: 4/8. `Preamble` is the preamble length in symbols.
  - `Submode` (FreeDV): 0: 1600, 1: 700C, 2: 700D, 3: 700E, 4: 2020, 5: 2020B. Other values are reserved.
  - `NameRef` points directly to a `NAME` chunk entry.

Flags:
| Bit     | Meaning                                      |
|---------|----------------------------------------------|
| 0       | active (0: deleted entry, ignored by the radio) |
| 1       | skip scan                                    |
| 2       | inhibit TX                                   |
| 3       | bookmark/star/favorite                       |
| 4       | encrypted                                    |
| 5       | signed                                       |
| 6       | direct mode (0: via repeater, 1: direct)     |
| *other* | *reserved*                                   |

Tone table, CTCSS (ID: tone in Hz):
| ID | Tone  | ID | Tone  | ID | Tone  | ID | Tone  | ID | Tone  |
|----|-------|----|-------|----|-------|----|-------|----|-------|
| 1  | 67.0  | 11 | 94.8  | 21 | 131.8 | 31 | 171.3 | 41 | 203.5 |
| 2  | 69.3  | 12 | 97.4  | 22 | 136.5 | 32 | 173.8 | 42 | 206.5 |
| 3  | 71.9  | 13 | 100.0 | 23 | 141.3 | 33 | 177.3 | 43 | 210.7 |
| 4  | 74.4  | 14 | 103.5 | 24 | 146.2 | 34 | 179.9 | 44 | 218.1 |
| 5  | 77.0  | 15 | 107.2 | 25 | 151.4 | 35 | 183.5 | 45 | 225.7 |
| 6  | 79.7  | 16 | 110.9 | 26 | 156.7 | 36 | 186.2 | 46 | 229.1 |
| 7  | 82.5  | 17 | 114.8 | 27 | 159.8 | 37 | 189.9 | 47 | 233.6 |
| 8  | 85.4  | 18 | 118.8 | 28 | 162.2 | 38 | 192.8 | 48 | 241.8 |
| 9  | 88.5  | 19 | 123.0 | 29 | 165.5 | 39 | 196.6 | 49 | 250.3 |
| 10 | 91.5  | 20 | 127.3 | 30 | 167.9 | 40 | 199.5 | 50 | 254.1 |

Tone table, DCS (ID: octal DCS code). Polarity is set by `ToneFlags`:
| ID   | Code | ID   | Code | ID   | Code | ID   | Code |
|------|------|------|------|------|------|------|------|
| 0x40 | 023  | 0x5A | 152  | 0x74 | 311  | 0x8E | 466  |
| 0x41 | 025  | 0x5B | 155  | 0x75 | 315  | 0x8F | 503  |
| 0x42 | 026  | 0x5C | 156  | 0x76 | 325  | 0x90 | 506  |
| 0x43 | 031  | 0x5D | 162  | 0x77 | 331  | 0x91 | 516  |
| 0x44 | 032  | 0x5E | 165  | 0x78 | 332  | 0x92 | 523  |
| 0x45 | 036  | 0x5F | 172  | 0x79 | 343  | 0x93 | 526  |
| 0x46 | 043  | 0x60 | 174  | 0x7A | 346  | 0x94 | 532  |
| 0x47 | 047  | 0x61 | 205  | 0x7B | 351  | 0x95 | 546  |
| 0x48 | 051  | 0x62 | 212  | 0x7C | 356  | 0x96 | 565  |
| 0x49 | 053  | 0x63 | 223  | 0x7D | 364  | 0x97 | 606  |
| 0x4A | 054  | 0x64 | 225  | 0x7E | 365  | 0x98 | 612  |
| 0x4B | 065  | 0x65 | 226  | 0x7F | 371  | 0x99 | 624  |
| 0x4C | 071  | 0x66 | 243  | 0x80 | 411  | 0x9A | 627  |
| 0x4D | 072  | 0x67 | 244  | 0x81 | 412  | 0x9B | 631  |
| 0x4E | 073  | 0x68 | 245  | 0x82 | 413  | 0x9C | 632  |
| 0x4F | 074  | 0x69 | 246  | 0x83 | 423  | 0x9D | 654  |
| 0x50 | 114  | 0x6A | 251  | 0x84 | 431  | 0x9E | 662  |
| 0x51 | 115  | 0x6B | 252  | 0x85 | 432  | 0x9F | 664  |
| 0x52 | 116  | 0x6C | 255  | 0x86 | 445  | 0xA0 | 703  |
| 0x53 | 122  | 0x6D | 261  | 0x87 | 446  | 0xA1 | 712  |
| 0x54 | 125  | 0x6E | 263  | 0x88 | 452  | 0xA2 | 723  |
| 0x55 | 131  | 0x6F | 265  | 0x89 | 454  | 0xA3 | 731  |
| 0x56 | 132  | 0x70 | 266  | 0x8A | 455  | 0xA4 | 732  |
| 0x57 | 134  | 0x71 | 271  | 0x8B | 462  | 0xA5 | 734  |
| 0x58 | 143  | 0x72 | 274  | 0x8C | 464  | 0xA6 | 743  |
| 0x59 | 145  | 0x73 | 306  | 0x8D | 465  | 0xA7 | 754  |

Tone IDs 51-63 and 168-255 are reserved.

Notes:
  - Frequencies are stored as `uint64_t`, unit: Hz.
  - Power is stored as `uint8_t` with 0.25dBm steps (`dec = enc \* 0.25dBm`). This covers 1mW up to over 2kW.
  - `EncrKey` and `SignKey` point to `KEYS` chunk entries for both encryption and authentication (private keys for signatures). Both fields can be left unused if the corresponding flags are not set.

### NAME chunk (32 bytes per entry)
Chunk structure:
  ```
  NAME_CHUNK = [
    NumNames (2B),
    Pad (2B),
    NumNames * NAME_DATA,
    ChunkCRC (4B),
  ]
  ```

The following structure is repeated for every name entry:
  ```
  NAME_DATA = [
    Name (32B, zero-padded),
  ]
  ```

### KEYS chunk (36 bytes per entry)
`KEYS` chunk is present only if required. Maximum key length is 256 bits.

Chunk structure:
  ```
  KEYS_CHUNK = [
    "KEYS",
    ChunkSize (4B),
    NumKeys (1B),
    Pad (3B),
    NumKeys * KEY_DATA,
    ChunkCRC (4B),
  ]
  ```

The following structure is repeated for every key entry:
  ```
  KEY_DATA = [
    Algorithm (1B),
    KeyLen (1B),
    KeyData (32B, zero-padded),
    Pad (2B),
  ]
  ```

Encryption/authentication algorithms:
| Algorithm ID | Name                            |
|--------------|---------------------------------|
| 0x00         | Scrambler                       |
| 0x01         | AES                             |
| 0x02         | RC4                             |
| 0x03         | TEA-1                           |
| 0x04         | TEA-2                           |
| 0x05         | TEA-3                           |
| 0x06         | TEA-4                           |
| 0x07         | ECDSA (secp256r1 curve)         |
| *other*      | *reserved*                      |

Notes:
  - `KeyLen` is the key size in bytes (1 to 32).

### DIAL chunk (8 bytes per entry)
This is a quick-dial list. The user selects an entry that configures the radio.
The `DIAL` chunk is present only if required/used.

Chunk structure:
  ```
  DIAL_CHUNK = [
    "DIAL",
    ChunkSize (4B),
    NumDial (2B),
    Pad (2B),
    NumDial * DIAL_DATA,
    ChunkCRC (4B),
  ]
  ```

The following structure is repeated for every dial entry:
  ```
  DIAL_DATA = [
    NameRef (2B),
    ChanRef (2B),
    KeyRef (1B),
    Pad (1B),
    ContRef (2B),
  ]
  ```

Selecting a dial entry tunes the radio to the referenced channel, then applies the overrides:
  - `ChanRef` points to a `CDAT` chunk entry and must not be "no reference".
  - If `KeyRef` is not `0xFF`, the referenced key replaces the channel's `EncrKey` and encryption is enabled,
    as if the channel's `encrypted` flag were set. If the channel's mode has no `EncrKey` field, the dial entry is invalid.
  - If `ContRef` is not `0xFFFF`, the ID of the referenced contact replaces the channel's destination:

    | Channel mode | Contact `Kind`  | Replaced field                    |
    |--------------|-----------------|-----------------------------------|
    | DMR          | 0x00            | `TG`, with `Private` cleared      |
    | DMR          | 0x01            | `TG`, with `Private` set          |
    | M17          | 0x02, 0x03      | `DST`                             |
    | TETRA        | 0x05            | `GSSI`                            |
    | P25          | 0x06            | `TGID`                            |
    | NXDN         | 0x07            | `TG`                              |
    | dPMR         | 0x08            | `ID`                              |

    Any other combination of channel mode and contact `Kind` makes the dial entry invalid.
    TETRA ISSI contacts (`Kind` 0x04) are not dial targets: TETRA dial entries make group calls only.

The channel entry itself is not modified.

### CONT chunk (12 bytes per entry)
This is the contact list - a look-up table for mode-dependent identifiers (IDs).
The `CONT` chunk is present only if required/used. The contents must be sorted by (`Kind`, `ID`).
`ID` is compared as an unsigned 48-bit little-endian integer.
That allows the look-up table to be searched using binary search.

Chunk structure:
  ```
  CONT_CHUNK = [
    "CONT",
    ChunkSize (4B),
    NumCont (2B),
    Pad (2B),
    NumCont * CONT_DATA,
    ChunkCRC (4B),
  ]
  ```

The following structure is repeated for every contact entry:
  ```
  CONT_DATA = [
    Kind (1B),
    ID (6B),
    NameRef (2B),
    Pad (3B),
  ]
  ```

Valid `Kind` fields are:
| `Kind`  | Meaning                   |
|---------|---------------------------|
| 0x00    | DMR talkgroup ID          |
| 0x01    | DMR private call ID       |
| 0x02    | M17 station ID            |
| 0x03    | M17 reflector ID          |
| 0x04    | TETRA ISSI                |
| 0x05    | TETRA GSSI                |
| 0x06    | P25 talkgroup ID          |
| 0x07    | NXDN talkgroup ID         |
| 0x08    | dPMR ID                   |
| *other* | *reserved*                |

### ZONE chunk (8 bytes per entry, 2 bytes per member)
This chunk holds zones and scan lists: named groups of channels. A channel can belong to any number of them.
The `ZONE` chunk is present only if required/used.

Chunk structure:
  ```
  ZONE_CHUNK = [
    "ZONE",
    ChunkSize (4B),
    NumZones (2B),
    NumMembers (2B),
    NumZones * ZONE_DATA,
    NumMembers * MemberRef (2B),
    Pad (2B, present only if NumMembers is odd),
    ChunkCRC (4B),
  ]
  ```

The following structure is repeated for every zone entry:
  ```
  ZONE_DATA = [
    NameRef (2B),
    Kind (1B),
    Pad (1B),
    FirstMember (2B),
    MemberCount (2B),
  ]
  ```

Notes:
  - `Kind`: 0: zone, 1: scan list. Other values are reserved.
  - A zone's members are the `MemberCount` consecutive `MemberRef` entries starting at index `FirstMember`.
  - `MemberRef` points to a `CDAT` chunk entry.
