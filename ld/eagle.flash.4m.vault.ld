/* Mini Split Buddy: the core's tools/sdk/ld/eagle.flash.4m1m.ld with _FS_end lowered from 0x405FA000 to 0x405F0000.
   sketch      @0x40200000 (~1019KB)
   empty       up to 0x40500000: update staging below _FS_start
   filesystem  @0x40500000 - 0x405F0000: not used; its last sector (0x405EF000) is settings copy B
   vault       @0x405F0000 - 0x405FA000: src/vault.h (settings vault and the online update's switches)
   eeprom      @0x405FB000: settings copy A
   rfcal       @0x405FC000
   wifi        @0x405FD000 */
MEMORY
{
  dport0_0_seg :                        org = 0x3FF00000, len = 0x10
  dram0_0_seg :                         org = 0x3FFE8000, len = 0x14000
  irom0_0_seg :                         org = 0x40201010, len = 0xfeff0
}

PROVIDE ( _FS_start = 0x40500000 );
PROVIDE ( _FS_end = 0x405F0000 );
PROVIDE ( _FS_page = 0x100 );
PROVIDE ( _FS_block = 0x2000 );
PROVIDE ( _EEPROM_start = 0x405fb000 );
/* The following symbols are DEPRECATED and will be REMOVED in a future release */
PROVIDE ( _SPIFFS_start = 0x40500000 );
PROVIDE ( _SPIFFS_end = 0x405F0000 );
PROVIDE ( _SPIFFS_page = 0x100 );
PROVIDE ( _SPIFFS_block = 0x2000 );

INCLUDE "local.eagle.app.v6.common.ld"
