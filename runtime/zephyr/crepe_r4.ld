/* Arduino UNO R4: the board's bootloader runs at every reset and uses the
 * RAM up to its stack top (0x200029d0 on the Minima, 0x20003990 on the
 * WiFi: dfu_minima.hex, dfu_wifi.hex), so a crash record below that is gone
 * before the shell reads it (review #31 L1; the higher one for both). */
ASSERT(!DEFINED(crepe_dump) || crepe_dump >= 0x20003990, "CREPE: crepe_dump lies in the RAM the UNO R4 bootloader overwrites at reset (below 0x20003990)")
