#ifndef __MODES_H__
#define __MODES_H__

/**
 * Operating modes, as stored in the Mode field of a CDAT entry.
 */
typedef enum
{
    PTSCD_MODE_FM     = 0x00,   /**< FM (also broadcast FM, with BW = 5) */
    PTSCD_MODE_AM     = 0x01,   /**< AM */
    PTSCD_MODE_LSB    = 0x02,   /**< Lower sideband */
    PTSCD_MODE_USB    = 0x03,   /**< Upper sideband */
    PTSCD_MODE_CW     = 0x04,   /**< Continuous Wave / Morse */
    PTSCD_MODE_RTTY   = 0x05,   /**< Radioteletype */
    PTSCD_MODE_APRS   = 0x06,   /**< Automatic Packet Reporting System */
    PTSCD_MODE_YSF    = 0x07,   /**< Yaesu System Fusion */
    PTSCD_MODE_DMR    = 0x08,   /**< DMR */
    PTSCD_MODE_P25    = 0x09,   /**< P25 */
    PTSCD_MODE_NXDN   = 0x0A,   /**< NXDN */
    PTSCD_MODE_TETRA  = 0x0B,   /**< TETRA */
    PTSCD_MODE_POCSAG = 0x0C,   /**< POCSAG */
    PTSCD_MODE_DPMR   = 0x0D,   /**< dPMR */
    PTSCD_MODE_DSTAR  = 0x0E,   /**< D-Star */
    PTSCD_MODE_LORA   = 0x0F,   /**< LoRa */
    PTSCD_MODE_M17    = 0x10,   /**< M17 */
    PTSCD_MODE_FREEDV = 0x11,   /**< FreeDV */

    PTSCD_MODE_CUSTOM_FIRST = 0xF0, /**< First implementation-specific mode */
    PTSCD_MODE_CUSTOM_LAST  = 0xFF, /**< Last implementation-specific mode */
} PTSCD_Modes_e;

#endif /* __MODES_H__ */
