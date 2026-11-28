# Portable, Transferable, Standardised Codeplug (PTSCD) proposal

This is the *Part 2* codeplug structure.
*Part 1* can be derived directly from it by splitting chunks into separate files.

## Chunks
The default byte order is little-endian, unless specified otherwise.

#### Order
Chunks appear in the following order: `MAGIC`, `META`, `CDAT`, `NAME`, followed by
zero or more tagged, optional chunks (`KEYS`, `DIAL`, `CONT`, and any future additions) in any order.
The mandatory chunks carry no tag and are located by their fixed position.

#### Alignment
Every chunk is a multiple of 4 bytes long and every entry starts at a 4-byte aligned
offset relative to the start of the codeplug, so that the codeplug can be read directly
from memory-mapped storage on devices that do not support unaligned access.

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
This applies to tagged, optional chunks (`KEYS`, `DIAL`, `CONT`, and any future additions).
Any future optional chunk type must begin with a 4-character tag followed by a 4-byte `ChunkSize` field,
so that parsers which do not recognize it can skip it safely.

#### References
All references to entries of other chunks (`NameRef`, `EncrKey`, `SignKey`, `*ChunkLoc`)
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
    Author (32B, null-padded),
    ToolVersion (16B, null-padded),
    ChunkCRC (4B),
  ]
  ```

### CDAT chunk (**Channel DATa**, 24 bytes per entry)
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
    FreqRX (4B),
    FreqTX (4B),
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
| 0x0E     | PMR446                    |
| 0x0F     | D-Star                    |
| 0x10     | LoRa                      |
| 0x11     | M17                       |
| 0x12     | FreeDV                    |
| 0xF0-0xFF| implementation-specific   |
| *other*  | *reserved*                |

Mode values `0xF0`-`0xFF` are reserved for custom, implementation-specific modes.
Codeplugs using them are not expected to be portable between implementations.


Per-mode data (always 9 bytes, unused space is zero-padded):
| Mode         | Structure (field sizes in bytes)                  |
|--------------|---------------------------------------------------|
| CW           | BW (1)                                            |
| LSB/USB      | BW (1)                                            |
| FM           | CTCSS_RX (1), CTCSS_TX (1), BW (1)                |
| TETRA        | ISSI (3), GSSI (3), CallType (1)                  |
| M17          | CAN (1), DST base40 (6), EncrKey (1), SignKey (1) |
| DMR          | CC/TS (1), TG (3), EncrKey (1)                    |
| *other*      | *TBF*                                             |

Note:
  - The `CC/TS` field structure is `(CC<<1) | TS`, where `TS` = 0 selects timeslot 1 and `TS` = 1 selects timeslot 2.
  - `NameRef` points directly to a `NAME` chunk entry.
  - CTCSS frequencies are referenced by an ID from the CTCSS table below. A value of 0 means that a particular CTCSS is unused.
  - `BW` byte defines the channel width: 0: 100Hz, 1: 2.7kHz, 2:6.25kHz, 3: 12.5kHz, 4: 25kHz, 5: 180kHz, and possibly other values for CW/SSB/LoRa/WBFM.
  - `CallType` is TETRA-specific.

Flags:
| Bit     | Meaning                                      |
|---------|----------------------------------------------|
| 0       | active                                       |
| 1       | skip scan                                    |
| 2       | inhibit TX                                   |
| 3       | bookmark/star/favorite                       |
| 4       | encrypted                                    |
| 5       | signed                                       |
| 6       | direct mode (0: via repeater, 1: direct)     |
| *other* | *reserved*                                   |

CTCSS table (ID: tone in Hz):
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

Notes:
  - Frequencies are stored as `uint32_t`, unit: Hz.
  - Power is stored as `uint8_t` with 0.25dBm steps (`dec = enc \* 0.25dBm`). This covers 1mW up to over 2kW.
  - `EncrKey` and `SignKey` point to `KEYS` chunk entries for both encryption and authentication (private keys for signatures). Both fields can be left unused if the corresponding flags are not set.

### NAME  chunk (32 bytes per entry)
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
    NAMEChunkLoc (2B),
    CDATChunkLoc (2B),
    KEYSChunkLoc (1B),
    Pad (3B),
  ]
  ```

### CONT chunk (12 bytes per entry)
This is the contact list - a look-up table for mode-dependent identifiers (IDs).
The `CONT` chunk is present only if required/used. The contents should be sorted by (`Kind`, `ID`).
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
    NAMEChunkLoc (2B),
    Pad (3B),
  ]
  ```

Valid `Kind` fields are:
| `Kind`  | Meaning                   |
|---------|---------------------------|
| 0x00    | DMR talkgroup ID          |
| 0x01    | DMR private call ID       |
| 0x02    | M17 SRC ID                |
| 0x03    | M17 reflector ID          |
| 0x04    | TETRA ISSI                |
| 0x05    | TETRA GSSI                |
| *other* | *reserved*                |
