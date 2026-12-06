// license:BSD-3-Clause
// copyright-holders:Ville Linde, Angelo Salese

/*
    Konami Viper System

    Driver by Ville Linde

    Software notes (as per Police 911)
    -- VL - 01.06.2011

    IRQs:

    IRQ0: ???               (Task 4)
    IRQ1: unused
    IRQ2: ???               Possibly UART? Accesses registers at 0xffe00008...f
    IRQ3: Sound             (Task 5)
    IRQ4: Voodoo3           Currently only for User Interrupt Command, maybe a more extensive handler gets installed later?

    I2C:  ???               (no task switch) U13 (ADC838) test fails if I2C doesn't work
    DMA0: unused
    DMA1: unused
    IIVPR3: unused

    Memory:

    0x000001E0:             Current task
    0x000001E1:             Current FPU task
    0x000001E4:             Scheduled tasks bitvector (bit 31 = task0, etc.)
    0x00000A00...BFF:       Task structures
                            0x00-03:    unknown
                            0x04:       unknown
                            0x05:       if non-zero, this task uses FPU
                            0x06-07:    unknown
                            0x08:       unknown mem pointer, task stack pointer?
                            0x0c:       pointer to task PC (also top of stack?)

    Sound:
    0x00001320:             A flag that's used when sound effects(?) are being played
    0x00001324:             Pointer to the data cache buffer to be used for loading and mixing BGM/SE.
                            Each buffer is 0x800 bytes in size and the game will switch between the two every IRQ3(?).
                            The original audio typically seems to be ADPCM which is then decoded and mixed in software.
    0x00001330:             L/R channel PCM data when a sound effect is played? Seems to be the last result when mixing down buffers.


    0x00000310:             Global timer 0 IRQ handler
    0x00000320:             Global timer 1 IRQ handler
    0x00000330:             Global timer 2 IRQ handler
    0x00000340:             Global timer 3 IRQ handler
    0x00000350:             IRQ0 handler
    0x00000360:             IRQ1 handler
    0x00000370:             IRQ2 handler
    0x00000380:             IRQ3 handler
    0x00000390:             IRQ4 handler
    0x000003a0:             I2C IRQ handler
    0x000003b0:             DMA0 IRQ handler
    0x000003c0:             DMA1 IRQ handler
    0x000003d0:             Message Unit IRQ handler

    0x000004e4:             Global timer 0 IRQ handler function ptr
    0x000004e8:             Global timer 1 IRQ handler function ptr
    0x000004ec:             Global timer 2 IRQ handler function ptr
    0x000004f0:             Global timer 3 IRQ handler function ptr


    IRQ0:       Vector 0x0004e020       Stack 0x000d4fa4
    IRQ1:       Vector 0x0000a5b8       Stack 0x0001323c    (dummy)
    IRQ2:       Vector 0x000229bc       Stack 0x000d4fa4
    IRQ3:       Vector 0x006a02f4       Stack 0x006afeb0
    IRQ4:       Vector 0x0068c354       Stack 0x0068cc54
    I2C:        Vector 0x00023138       Stack 0x000d4fa4


    Functions of interest:

    0x0000f7b4:     SwitchTask()
    0x0000c130:     ScheduleTask()
    0x00009d00:     LoadProgram(): R3 = ptr to filename

    TODO:
    - needs a proper way to dump security dongles, anything but p9112 has placeholder ROM for
      ds2430.
    - Voodoo 3 has issues with LOD minimums, cfr. mocapglf where card check don't display a bar
      near the percentage;
    - convert i2c to be a real i2c-compliant device;
    - hookup adc0838, reads from i2c;
    - convert epic to be a device, make it input_merger/irq_callback compliant;
    - (more intermediate steps for proper PCI conversions here)
    - sscopex: attract mode black screens (coin still works), sogeki/sscopefh are unaffected;
    - mocapglf, sscopefh, sscopex: implement 2nd screen output, controlled by IP90C63A;
    \- sscopex/sogeki desyncs during gameplay intro, leaves heavy trails in gameplay;
    - ppp2nd: hangs when selecting game mode from service (manages to save);
    - wcombatj: gets stuck on network check;
    - thrild2c: bad CF dump (blue screens because of it);
    - all games needs to be verified against factory settings
      (game options, coin options & sound options often don't match "green colored" defaults)

    Other notes:
    - "Distribution error" means there's a region mismatch.
    - Hold TEST while booting (from the very start) to initialize the RTC for most games.
    - It seems that p911 has 3 unique regional images: U/E, K/A, and J. If you try booting,
      for example, U region on a K/A image, it won't find some files and will error
      out with "distribution error".
    - mocapglf: enable "show diag" at boot then disable it once the diag text appears.
      This will allow game to bypass the I/O SENSOR error later on.

===================================================================================================

Konami Viper Hardware Overview (last updated 5th June 2011 10:56pm)

Games on this hardware include:

Konami
Game ID  Year    Game
--------------------------------------------------------------------------------------------------------------------
GK922    2000    Code One Dispatch
G????    2001    ParaParaParadise 2nd Mix
GM941    2000    Driving Party: Racing in Italy (World) / GTI Club: Corso Italiano (Japan) / GTI Club 2 (USA?)
G?A00    2000    Police 911 (USA) / Police 24/7 (World) / The Keisatsukan: Shinjuku 24-ji (Asia/Japan/Korea)
GKA13    2001    Silent Scope EX (USA/World) / Sogeki (Japan)
G?A29    2001    Mocap Boxing
G?A30    2002    Blade of Honor (USA) / Tsurugi (World/Japan)
GMA41    2001    Thrill Drive 2
G?A45    2001    Boxing Mania
G*B11    2001    Police 911 2 (USA) / Police 24/7 2 (World) / The Keisatsukan 2: Zenkoku Daitsuiseki Special (Japan)
G?B33    2001    Mocap Golf
G?B41    2001    Jurassic Park III
G?B4x    2002    Xtrial Racing
G?C09    2002    Mahjong Fight Club
G?C22    2002    World Combat (USA/Japan/Korea) / Warzaid (Europe)

PCB Layout
----------
Early revision - GM941-PWB(A)B (CN13/15/16 not populated and using 941A01 BIOS)
Later revision - GM941-PWB(A)C (with 941B01 BIOS)
Copyright 1999 KONAMI
  |----------------------------------------------------------|
  |            LA4705      6379AL                            |
|-|  TD62064                               14.31818MHz   CN15|
|                  3793-A                                    |
|     |------|                            |--------|         |
|J    |056879|                            |3DFX    |MB81G163222-80
|A    |      |PQR0RV21                    |355-0024|         |
|M    |------|          XC9572XL          |-030    |MB81G163222-80
|M                                        |--------|         |
|A                                    MB81G163222-80         |
|    ADC0838           |------------|          MB81G163222-80|
|    LM358             |MOTOROLA    |                        |
|                      XPC8240LZU200E  33.868MHz         CN13|
|-| PC16552            |            |                        |
  |           PQ30RV21 |            |        CY7C199         |
|-|                    |            |                        |
|                      |------------|        XCS10XL         |
|                 48LC2M32B2   48LC2M32B2                    |
|2                                                           |
|8                                       CN17                |
|W       XC9536(1)  XC9536(2)        |-------------|         |
|A                                   |  DUAL       |         |
|Y                                   |  PCMCIA     |         |
|                     M48T58Y.U39    |  SLOTS      |         |
|                                    |             |         |
|           29F002                   |             |     CN16|
|-|                       DS2430.U37 |             |         |
  | DIP(4)  CN4 CN5 CN7         CN9  |             |  CN12   |
  |----------------------------------|-------------|---------|
Notes:
XPC8240LZU200E - Motorola XPC8240LZU200E MPC8420 PPC603e-based CPU (TBGA352 @ U38). Clock input is 33.868MHz
                Chip rated at 200MHz so likely clock is 33.868 x6 = 203.208MHz
         3DFX - 3DFX Voodoo III 3500 graphics chip with heatsink (BGA @ U54). Clock input 14.31818MHz
                Full markings: 355-0024-030 F26664.10C 0025 20005 TAIWAN 1301
   48LC2M32B2 - Micron Technology 48LC2M32B2-6 2M x32-bit (512k x 32 x 4 banks = 64MB) 166MHz Synchronous
                DRAM (TSOP86 @ U28 & U45)
MB81G163222-80 - Fujitsu MB81G163222-80 256k x 32-bit x 2 banks Synchronous Graphics DRAM (TQFP100 @ U53, U56, U59 & U60)
      CY7C199 - Cypress Semiconductor CY7C199-15VC 32k x8 SRAM (SOJ28 @ U57)
      PC16552 - National Semiconductor PC16552D Dual Universal Asynchronous Receiver/Transmitter with FIFO's (PLCC44 @ U7)
    XC9536(1) - Xilinx XC9536 In-System Programmable CPLD stamped 'M941A1' (PLCC44 @ U17)
    XC9536(2) - Xilinx XC9536 In-System Programmable CPLD stamped 'M941A2' (PLCC44 @ U24)
     XC9572XL - Xilinx XC9572XL High Performance CPLD stamped 'M941A3A' (PLCC44 @ U29)
      XCS10XL - Xilinx XCS10XL Spartan-XL FPGA (TQFP100 @ U55)
       056879 - Konami 056879 custom IC (QFP120 @ U15)
     PQ30RV21 - Sharp PQ30RV21 low-power voltage regulator (5 Volt to 3 Volt)
       LA4705 - Sanyo LA4705 15W 2-channel power amplifier (SIP18)
        LM358 - National Semiconductor LM358 low power dual operational amplifier (SOIC8 @ U14)
       6379AL - NEC uPC6379AL 2-channel 16-bit D/A converter (SOIC8 @ U30)
      ADC0838 - National Semiconductor ADC0838 Serial I/O 8-Bit A/D Converters with Multiplexer Options (SOIC20 @ U13)
       DS2430 - Dallas DS2430 256-bits 1-Wire EEPROM.
      M48T58Y - ST Microelectronics M48T58Y Timekeeper RAM (DIP28 @ U39).
       29F002 - Fujitsu 29F002 256k x8 EEPROM stamped '941B01' (PLCC44 @ U25). Earlier revision stamped '941A01'
      CN4/CN5 - RCA-type network connection jacks
          CN7 - 80 pin connector (unused in all games?)
          CN9 - DIN5 socket for dongle. Dongle is a DIN5 male plug containing a standard DS2430 wired to
                DIN pins 2, 3 & 4. Pin 1 NC, Pin 2 GND, Pin 3 DATA, Pin 4 NC, Pin 5 NC. If the dongle is
                required and plugged in it overrides the DS2430 on the main board. Without the (on-board)
                DS2430 the PCB will complain after the CF check with HARDWARE ERROR. If the DS2430 is not
                correct for the game the error given is RTC BAD even if the RTC is correct. Most games don't require
                a dongle and accept any DS2430 on the main board.
         CN12 - 4 pin connector (possibly stereo audio output?)
         CN13 - Power connector for plug-in daughterboard
    CN15/CN16 - Multi-pin IDC connectors for plug-in daughterboard (see detail below)
         CN17 - Dual PCMCIA slots. Usually only one slot is used containing a PCMCIA to CF adapter. The entire game
                software resides on the CF card. Games use 32M, 64M and 128M CF cards. In many cases a different
                CF card version of the same game can be swapped and the existing RTC works but sometimes the RTC data
                needs to be re-initialised to factory defaults by entering test mode. Sometimes the game will not boot
                and gives error RTC BAD meaning the RTC is not compatible with the version or the dongle is required.
                See DS2430 below for more info.
       28-WAY - Edge connector used for connecting special controls such as guns etc.
       DIP(4) - 4-position DIP switch. Switch 1 skips the CF check for a faster boot-up. The others appear unused?

[DS2430] Has 256 bits x8 EEPROM (32 bytes), 64 bits x8 (8 bytes)
    one-time programmable application register and unique factory-lasered and tested 64-bit
    registration number (8-bit family code + 48-bit serial number + 8-bit CRC) (TO-92 @ U37)
    The OTP application register on the common DS2430 and the Police 911 2 DS2430 are not programmed
    (application register reads all 0xFF and the status register reads back 0xFF), so it's probably safe
    to assume they're not used on any of them.
    It appears the DS2430 is not protected from reading and the unique silicon serial number is
    included in the 40 byte dump. This serial number is used as a check to verify the NVRAM and DS2430.
    In the Police 911 2 NVRAM dump the serial number of the DS2430 is located at 0x002A and 0x1026
    If the serial number in the NVRAM and DS2430 match then they are paired and the game accepts the NVRAM.
    If they don't match the game requires an external DS2430 (i.e. dongle) and flags the NVRAM as 'BAD'
    The serial number is not present in the CF card (2 different Police 911 2 cards of the same version
    were dumped and matched).
    When the lasered ROM is read from the DS2430, it comes out from LSB to MSB (family code, LSB of
    S/N->MSB of S/N, CRC)
    For Police 911 2 that is 0x14 0xB2 0xB7 0x4A 0x00 0x00 0x00 0x83
    Family code=0x14
    S/N=0x0000004AB7B2
    CRC=0x83
    In a DS2430 dump, the first 32 bytes is the EEPROM and the lasered ROM is 8 bytes and starts at 0x20h
    For Police 911 2 that is....
    00000000h CB 9B 56 EC A0 4C 87 53 51 46 28 E7 00 00 00 74
    00000010h 30 A9 C7 76 B9 85 A3 43 87 53 50 42 1A E7 FA CF
    00000020h 14 B2 B7 4A 00 00 00 83
    It may be possible to hand craft a DS2430 for a dongle-protected version of a game simply by using
    one of the existing DS2430 dumps and adjusting the serial number found in a dump of the NVRAM to pair them
    or adjusting the serial number in the NVRAM to match the serial number found in one of the dumped DS2430s.
    This Police 911 2 board was upgraded from Police 911 by plugging in the dongle and changing the CF card.
    The NVRAM had previously died and the board was dead. Normally for a Viper game that is fatal. Using
    the NVRAM from Police 911 allowed it to boot and then the NVRAM upgraded itself with some additional
    data (the original data remained untouched). This means the dongle does more than just protect the game.
    Another interesting fact about this upgrade is it has been discovered that the PCB can write to the
    external DS2430 in the dongle. This has been proven because the serial number of the DS2430 soldered
    on the PCB is present in the EEPROM area of the Police 911 2 DS2430.
    Here is a dump of the DS2430 from Police 911. Note the EEPROM area is empty and the serial number (from 0x20 onwards)
    is present in the above Police 911 2 DS2430 dump at locations 0x11, 0x10 and 0x0F
    00000000h FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF
    00000010h FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF
    00000020h 14 A9 30 74 00 00 00 E7
    This proves that the EEPROM area in the DS2430 is unused by an unprotected game and in fact the on-board
    DS2430 is completely unused by an unprotected game. That is why any unprotected game will work on any
    Viper PCB regardless of the on-board DS2430 serial number.
    The existing DS2430 'common' dump used in the unprotected games was actually from a (dongle-protected)
    Mahjong Fight Club PCB but that PCB was used to test and run all of the unprotected Viper games.

[M48T58Y] When this dies (after 10 year lifespan)
    the game will complain with error RTC BAD then reset. The data inside the RTC can not be hand created
    (yet) so to revive the PCB the correct RTC data must be re-programmed to a new RTC and replaced
    on the PCB.
    Regarding the RTC and protection-related checks....
    "RTC OK" checks 0x0000->0x0945 (i.e. I can clear the contents after 0x0945 and the game will still
    happily boot). The NVRAM contents are split into chunks, each of which are checksummed.  It is a 16-bit checksum,
    computed by summing two consecutive bytes as a 16-bit integer, where the final sum must add up to 0xFFFF (mod
    65536).  The last two bytes in the chunk are used to make the value 0xFFFF.  There doesn't appear to be a
    complete checksum over all the chunks (I can pick and choose chunks from various NVRAMs, as long as each chunk
    checksum checks out). The important chunks for booting are the first two.
    The first chunk goes from 0x0000-0x000F.  This seems to be a game/region identifier, and doesn't like its
    contents changed (I didn't try changing every byte, but several of the bytes would throw RTC errors, even with a
    fixed checksum).  I'd guess that the CF verifies this value, since it's different for every game (i.e. Mocap
    Boxing NVRAM would have a correct checksum, but shouldn't pass Police 911 checks).
    The second chunk goes from 0x0010-0x0079.  This seems to be a board identifier.  This has (optionally)
    several fields, each of which are 20 bytes long.  I'm unsure of the first 6 bytes, the following 6
    bytes are the DS2430A S/N, and the last 8 bytes are a game/region/dongle identifier.  If running
    without a dongle, only the first 20 byte field is present.  With a dongle, a second 20 byte field will
    be present.  Moving this second field into the place of the first field (and fixing the checksum)
    doesn't work, and the second field will be ignored if the first field is valid for the game (and in
    which case the dongle will be ignored).  For example, Police 911 will boot with a valid first field,
    with or without the second field, and with or without the dongle plugged in.  If you have both fields,
    and leave the dongle plugged in, you can switch between Police 911 and Police 911/2 by simply swapping
    CF cards.

The PCB pinout is JAMMA but the analog controls (pots for driving games mostly) connect to pins on the JAMMA connector.
The 2 outer pins of each pot connect to +5V and GND. If the direction of control is opposite to what is expected simply
reverse the wires.
The centre pin of each pot joins to the following pins on the JAMMA connector.....
Pin 25 Parts side  - GAS POT
Pin 25 Solder side - STEERING POT
Pin 26 Parts side  - HANDBRAKE POT (if used, for example Xtrial Racing)
Pin 26 Solder side - BRAKE POT

For the gun games (Jurassic Park III and Warzaid) the gun connects to the 28 way connector like this......
Pin 1 Parts side        - Gun optical input
Pin 2 Parts side        - Ground
Pin 3 Parts side        - +5V
Jamma pin 22 parts side - Gun trigger

Player 2 gun connects to the same pin numbers on the solder side.

Jurassic Park III also uses 2 additional buttons for escaping left and right. These are wired to buttons on the Jamma
connector.

Additionally on the 28-WAY connector is...
Pin 7 parts side       - Serial TX
Pin 7 solder side      - Serial RX
Pin 8 solder side      - GND (used by serial)

Pin 9 parts side       - SP_LP (outputs to SP-F, front speaker)
Pin 9 solder side      - SP_LN
Pin 9 parts side       - SP_RP (output splits into SP-BL and SP-BR, rear speaker(s))
Pin 9 solder side      - SP_RN


Measurements
------------
X1    - 33.86803MHz
X2    - 14.31700MHz
HSync - 24.48700kHz
VSync - 58.05630Hz


Additional PCBs
---------------

GQA13-PWB(D)
Copyright 2000 KONAMI
          |--------------------|
          | MB81G163222-80     |
          |               40MHz|
          |                 CN4|
          | IP90C63A           |
          |----|            CN2|
               |               |
               |               |
               |               |
               |            CN3|
               |               |
|--------------|               |
|                            |-|
|        IP90C63A            |
|                            |-|
| MB81G163222-80               |
|----------|     XC9536XL  CN1 |
           |----------------|  |
                            |  |
                            |  |
                            | *|
                            |  |
                            |  |
                            |  |
                            |  |
                            |  |
                            |  |
                            |  |
                            |CN5
                            |--|
Notes:
     This PCB is used with Mocap Golf only and drives the 2 external monitors.
     An almost identical PCB is used with Silent Scope EX but the sticker says '15KHz x2' and the
     CPLD is likely different. This most likely drives the small monitor inside the gun sight.

     XC9536XL - Xilinx XC9536 In-System Programmable CPLD stamped 'QB33A1' (PLCC44)
            * - sticker '24KHz x2'
MB81G163222-80 - Fujitsu MB81G163222-80 256k x 32-bit x 2 banks Synchronous Graphics DRAM (TQFP100)
     IP90C63A - i-Chips IP90C63A Video Controller chip (QFP144)
          CN1 - Power connector, plugs into CN13 on main board
      CN2/CN3 - Video output connector to external monitors
      CN4/CN5 - Multi-pin IDC connectors joining to main board CN15/CN16


I/O Board for Mocap Golf
----------------------------------
Board#: OMZ-3DCPU
The I/O board and hook-up is very similar to the gun board used on
House Of The Dead 2 (NAOMI).
The I/O board talks to the main board via a MAX232 TX/RX connection.
The MCU is a ROM-less NEC D784031GC.
EPROM is common 27C512 EPROM. End of the ROM shows plain text
'COPYRIGHT(C) OHMIC 1997-1998'
The rest of the board just contains lots of opamps, logic, a DC-DC converter,
resistors/caps/diodes/inductors, LM7805 5V regulator, MAX232, 2MHz XTAL,
some pots, 2-position dipsw (both on, pulls MCU pins 77 & 78 to ground),
VCO (2x BA7042), dual frequency synthesizer (BU2630) and a bunch of
connectors.
The monitor has a lot of LED sensors around the edge. The sensors
are the same type used by Sega gun games like Too Spicy, HOTD2 etc.
The sensors are linked together (like Christmas tree lights) and plug into the
I/O board. The gun/golf club plugs into the gun connectors.
There are 2 gun connectors on the board but as far as I know Mocap Golf is
a single player game, although network/e-Amusement might be possible.
The golf club acts like a LED gun. PCB power input is 12V.
*/

#include "emu.h"

#include "bus/ata/ataintf.h"
#include "bus/ata/hdd.h"
#include "cpu/powerpc/ppc.h"
#include "cpu/upd78k/upd78k4.h"
#include "machine/adc083x.h"
#include "machine/ds2430a.h"
#include "machine/input_merger.h"
#include "machine/ins8250.h"
#include "machine/k056230.h"
#include "machine/pci.h"
#include "machine/timekpr.h"
#include "machine/timer.h"
#include "sound/dmadac.h"
#include "video/voodoo_banshee.h"

#include "emuopts.h"
#include "emupal.h"
#include "hires3d.h"
#include "screen.h"
#include "speaker.h"

#include <bit>
#include <iostream>
#include <vector>

// configurable logging
//#define LOG_WARN  (1U << 1)
#define LOG_I2C     (1U << 2)
#define LOG_IRQ     (1U << 3)
#define LOG_TIMER   (1U << 4)

#define VERBOSE (LOG_GENERAL)
//#define LOG_OUTPUT_STREAM std::cout

#include "logmacro.h"

#include "wcombatl.lh"

#define LOGI2C(...)     LOGMASKED(LOG_I2C,     __VA_ARGS__)
#define LOGIRQ(...)     LOGMASKED(LOG_IRQ,     __VA_ARGS__)
#define LOGTIMER(...)   LOGMASKED(LOG_TIMER,   __VA_ARGS__)

namespace {

// MPC8240 PCI host, config space only
class viper_host_device : public pci_host_device
{
public:
	viper_host_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock = 0);

	// config address/data ports as seen from the big-endian 64-bit CPU bus
	uint64_t cfg_addr_r() { return uint64_t(swapendian_int32(config_address)) << 32; }
	void cfg_addr_w(uint64_t data) { config_address_w(0, swapendian_int32(uint32_t(data >> 32))); }
	uint64_t cfg_data_r() { return uint64_t(swapendian_int32(config_data_r(0))) << 32; }
	void cfg_data_w(uint64_t data) { config_data_w(0, swapendian_int32(uint32_t(data >> 32))); }

protected:
	enum
	{
		AS_PCI_MEM = 1,
		AS_PCI_IO = 2
	};

	virtual void device_start() override ATTR_COLD;

	virtual space_config_vector memory_space_config() const override ATTR_COLD;

	virtual void config_map(address_map &map) override ATTR_COLD;

private:
	address_space_config m_pci_mem_config;
	address_space_config m_pci_io_config;

	uint32_t m_regs[256/4];
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(VIPER_HOST, viper_host_device, viper_host_device, "viper_host", "Motorola MPC8240 PCI host (Viper)")

viper_host_device::viper_host_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock)
	: pci_host_device(mconfig, VIPER_HOST, tag, owner, clock)
	, m_pci_mem_config("pci_mem", ENDIANNESS_LITTLE, 32, 32)
	, m_pci_io_config("pci_io", ENDIANNESS_LITTLE, 32, 32)
{
}

device_memory_interface::space_config_vector viper_host_device::memory_space_config() const
{
	auto r = pci_bridge_device::memory_space_config();
	r.emplace_back(std::make_pair(AS_PCI_MEM, &m_pci_mem_config));
	r.emplace_back(std::make_pair(AS_PCI_IO, &m_pci_io_config));
	return r;
}

void viper_host_device::device_start()
{
	pci_host_device::device_start();

	// the Voodoo 3 is mapped by the driver, keep the PCI side off the CPU space
	set_spaces(&space(AS_PCI_MEM), &space(AS_PCI_IO));
	memory_window_start = 0;
	memory_window_end   = 0xffffffff;
	memory_offset       = 0;
	io_window_start = 0;
	io_window_end   = 0xffffffff;
	io_offset       = 0;

	std::fill(std::begin(m_regs), std::end(m_regs), 0);
	save_item(NAME(m_regs));
}

void viper_host_device::config_map(address_map &map)
{
	// plain register file, the header is not decoded either
	map(0x00, 0xff).lrw32(
			NAME([this] (offs_t offset) -> uint32_t { return m_regs[offset]; }),
			NAME([this] (offs_t offset, uint32_t data, uint32_t mem_mask) { COMBINE_DATA(&m_regs[offset]); }));
}


namespace {

// 3dfx Voodoo 3 config space, the card is mapped by the driver
class viper_voodoo3_pci_device : public pci_device
{
public:
	viper_voodoo3_pci_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock = 0);

protected:
	virtual void device_start() override ATTR_COLD;

	virtual void config_map(address_map &map) override ATTR_COLD;

private:
	uint32_t m_regs[0x100];

	uint32_t reg_r(offs_t offset);
	void reg_w(offs_t offset, uint32_t data);
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(VIPER_VOODOO3_PCI, viper_voodoo3_pci_device, viper_voodoo3_pci_device, "viper_voodoo3_pci", "3dfx Voodoo 3 PCI config (Viper)")


/*****************************************************************************

    Serial boards of the Viper games, on a channel of the PC16552: they
    follow the line settings the game gives the channel, and send queued
    bytes

*****************************************************************************/

namespace {

class viper_serial_board_device : public device_t, public device_serial_interface
{
public:
	auto txd_handler() { return m_txd.bind(); }
	void rxd_w(int state) { device_serial_interface::rx_w(state); }

	// the line settings the game gives the channel
	void set_line(u32 divisor, u8 lcr);

protected:
	viper_serial_board_device(const machine_config &mconfig, device_type type, const char *tag, device_t *owner, u32 clock, u32 divisor);

	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

	virtual void rcv_complete() override;
	virtual void tra_callback() override;
	virtual void tra_complete() override;

	// a byte from the game
	virtual void received(u8 data) { }

	// queue bytes to send; true when the game set the line up and the
	// previous ones were sent
	bool ready() const { return m_line_set && m_queue.empty(); }
	void send(u8 const *data, size_t length);

	// boards sharing a UART tell from its rate which one the game talks to
	bool line_is_default() const { return !m_line_set || (m_line_divisor == m_divisor); }

private:
	devcb_write_line m_txd;
	u32 const m_divisor;                // the rate until the game sets one
	u32 m_line_divisor = 0;
	bool m_line_set = false;
	std::vector<u8> m_queue;
	size_t m_sent = 0;
};

viper_serial_board_device::viper_serial_board_device(const machine_config &mconfig, device_type type, const char *tag, device_t *owner, u32 clock, u32 divisor)
	: device_t(mconfig, type, tag, owner, clock)
	, device_serial_interface(mconfig, *this)
	, m_txd(*this)
	, m_divisor(divisor)
{
}

void viper_serial_board_device::device_start()
{
	save_item(NAME(m_line_set));
	save_item(NAME(m_line_divisor));
	save_item(NAME(m_queue));
	save_item(NAME(m_sent));
}

void viper_serial_board_device::device_reset()
{
	set_data_frame(1, 8, PARITY_NONE, STOP_BITS_1);
	set_rate(clock(), m_divisor * 16);
	m_line_set = false;
	m_queue.clear();
	m_sent = 0;
	m_txd(1);
}

void viper_serial_board_device::set_line(u32 divisor, u8 lcr)
{
	int const bits = (lcr & 3) + 5;
	stop_bits_t const stop = !BIT(lcr, 2) ? STOP_BITS_1 : (bits == 5) ? STOP_BITS_1_5 : STOP_BITS_2;
	parity_t parity = PARITY_NONE;
	if (BIT(lcr, 3))
		parity = BIT(lcr, 5) ? (BIT(lcr, 4) ? PARITY_SPACE : PARITY_MARK) : (BIT(lcr, 4) ? PARITY_EVEN : PARITY_ODD);
	set_data_frame(1, bits, parity, stop);
	if (divisor)
	{
		set_rate(clock(), divisor * 16);
		m_line_divisor = divisor;
		m_line_set = true;
	}
}

void viper_serial_board_device::send(u8 const *data, size_t length)
{
	m_queue.insert(m_queue.end(), data, data + length);
	if (is_transmit_register_empty())
		tra_complete();
}

void viper_serial_board_device::rcv_complete()
{
	receive_register_extract();
	received(get_received_char());
}

void viper_serial_board_device::tra_callback()
{
	m_txd(transmit_register_get_data_bit());
}

void viper_serial_board_device::tra_complete()
{
	if (m_sent < m_queue.size())
		transmit_register_setup(m_queue[m_sent++]);
	if (m_sent == m_queue.size())
	{
		m_queue.clear();
		m_sent = 0;
	}
}

} // anonymous namespace


/*****************************************************************************

    Police 911 body sensor (game A00)

    Two distance sensors above the player, one on each side: it streams
    four-byte frames on UART B, two bytes below 0x40 and the distances to
    the player's head from each sensor (0x20 to 0xfc). The game takes the
    lateral position from their difference and how far down the head is
    from their sum, relative to where the player stood when it started
    measuring; here the player leans left or right or ducks with inputs

*****************************************************************************/

namespace {

class p911_body_sensor_device : public viper_serial_board_device
{
public:
	p911_body_sensor_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock = 0);

	// it sends only while the board asserts RTS (active low)
	void rts_w(int state) { m_rts = !state; }

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;
	virtual ioport_constructor device_input_ports() const override ATTR_COLD;

private:
	TIMER_CALLBACK_MEMBER(report);

	required_ioport m_body;
	emu_timer *m_timer = nullptr;
	bool m_rts = false;
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(P911_BODY_SENSOR, p911_body_sensor_device, p911_body_sensor_device, "p911_body_sensor", "Police 911 body sensor")

namespace {

p911_body_sensor_device::p911_body_sensor_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: viper_serial_board_device(mconfig, P911_BODY_SENSOR, tag, owner, clock, 26)
	, m_body(*this, "BODY")
{
}

static INPUT_PORTS_START( p911_body_sensor )
	PORT_START("BODY")
	PORT_BIT( 0x01, IP_ACTIVE_HIGH, IPT_OTHER ) PORT_NAME("Body Lean Left") PORT_CODE(KEYCODE_LEFT) PORT_CODE(KEYCODE_C) PORT_CODE(JOYCODE_X_LEFT_SWITCH)
	PORT_BIT( 0x02, IP_ACTIVE_HIGH, IPT_OTHER ) PORT_NAME("Body Lean Right") PORT_CODE(KEYCODE_RIGHT) PORT_CODE(KEYCODE_V) PORT_CODE(JOYCODE_X_RIGHT_SWITCH)
	PORT_BIT( 0x04, IP_ACTIVE_HIGH, IPT_OTHER ) PORT_NAME("Body Duck") PORT_CODE(KEYCODE_DOWN) PORT_CODE(JOYCODE_Y_DOWN_SWITCH)
INPUT_PORTS_END

ioport_constructor p911_body_sensor_device::device_input_ports() const
{
	return INPUT_PORTS_NAME(p911_body_sensor);
}

void p911_body_sensor_device::device_start()
{
	viper_serial_board_device::device_start();
	m_timer = timer_alloc(FUNC(p911_body_sensor_device::report), this);
	save_item(NAME(m_rts));
}

void p911_body_sensor_device::device_reset()
{
	viper_serial_board_device::device_reset();
	m_timer->adjust(attotime::from_msec(8), 0, attotime::from_msec(8));
}

TIMER_CALLBACK_MEMBER(p911_body_sensor_device::report)
{
	if (!m_rts || !ready())
		return;

	// distances from the left and right sensors: standing, leaning (closer
	// to one sensor, farther from the other) or ducking (farther from both)
	u8 const body = m_body->read();
	int const height = BIT(body, 2) ? 0xb0 : 0x60;
	int const lean = (BIT(body, 0) ? -0x50 : 0) + (BIT(body, 1) ? 0x50 : 0);
	u8 const frame[4] = { 0x00, 0x00, u8(std::clamp(height + lean, 0x20, 0xfc)), u8(std::clamp(height - lean, 0x20, 0xfc)) };
	send(frame, 4);
}

} // anonymous namespace


/*****************************************************************************

    Police 911 sensor board (game A00)

    Talks to the game on UART A (the first channel of the PC16552) in
    frames of '@', two hex digits of length, that many characters and two
    hex digits of their sum (folded below 0x100 by subtracting 0xff). On
    its own it reports "T" and eight hex digits, the time of its clock as
    the game counts it (seconds, from the date it keeps in the M48T58), and
    "D" and two hex digits, the region it is set for (0 JAE, 1 UAE, 2 EAE,
    3 AAE, 4 KAE); at power on the game waits for both, then checks the
    time against its own clock and the region against its identity.

*****************************************************************************/

namespace {

class p911_sensor_device : public viper_serial_board_device
{
public:
	p911_sensor_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock = 0);

	template <typename T> void set_timekeeper(T &&tag) { m_rtc.set_tag(std::forward<T>(tag)); }
	void set_region(u8 region) { m_region = region; }

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;
	virtual ioport_constructor device_input_ports() const override ATTR_COLD;

	virtual void received(u8 data) override;

private:
	TIMER_CALLBACK_MEMBER(report);
	void send_frame(std::string const &text);
	u32 clock_seconds();

	required_device<timekeeper_device> m_rtc;
	required_ioport m_fitted;
	emu_timer *m_timer = nullptr;
	u8 m_region = 3;
	bool m_time_next = true;            // reports alternate between the time and the region
	std::string m_frame;                // frame being received from the game
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(P911_SENSOR, p911_sensor_device, p911_sensor_device, "p911_sensor", "Police 911 sensor board")

namespace {

p911_sensor_device::p911_sensor_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: viper_serial_board_device(mconfig, P911_SENSOR, tag, owner, clock, 55)
	, m_rtc(*this, finder_base::DUMMY_TAG)
	, m_fitted(*this, "FITTED")
{
}

static INPUT_PORTS_START( p911_sensor )
	// only fitted at the factory: the game sets the machine up from it
	PORT_START("FITTED")
	PORT_CONFNAME( 0x01, 0x00, "Factory setup board" )
	PORT_CONFSETTING( 0x00, DEF_STR( No ) )
	PORT_CONFSETTING( 0x01, DEF_STR( Yes ) )
INPUT_PORTS_END

ioport_constructor p911_sensor_device::device_input_ports() const
{
	return INPUT_PORTS_NAME(p911_sensor);
}

void p911_sensor_device::device_start()
{
	viper_serial_board_device::device_start();
	m_timer = timer_alloc(FUNC(p911_sensor_device::report), this);
	save_item(NAME(m_time_next));
}

void p911_sensor_device::device_reset()
{
	viper_serial_board_device::device_reset();
	m_frame.clear();
	m_timer->adjust(attotime::from_msec(100), 0, attotime::from_msec(100));
}

u32 p911_sensor_device::clock_seconds()
{
	// the date the M48T58 keeps (BCD), counted as the game counts it
	auto const bcd = [this] (offs_t offset, u8 tens) { u8 const value = m_rtc->read(offset); return ((value >> 4) & tens) * 10 + (value & 0x0f); };
	s32 const seconds = bcd(0x1ff9, 7), minutes = bcd(0x1ffa, 7), hours = bcd(0x1ffb, 3);
	s32 const date = bcd(0x1ffd, 3), month = bcd(0x1ffe, 1) - 1, year = bcd(0x1fff, 15) + 100;
	s32 const shifted = (month < 2) ? (month + 10) : (month - 2);
	u32 const days = u32(((year - 100 + ((month >= 2) ? 1 : 0)) * 1461 + 3) >> 2) + u32((shifted * 153 + 2) / 5) + date - 1 - 306;
	return days * 86400 + hours * 3600 + minutes * 60 + seconds;
}

TIMER_CALLBACK_MEMBER(p911_sensor_device::report)
{
	if (!m_fitted->read() || !ready())
		return;
	if (m_time_next)
		send_frame(util::string_format("T%08X", clock_seconds()));
	else
		send_frame(util::string_format("D%02X", m_region));
	m_time_next = !m_time_next;
}

void p911_sensor_device::send_frame(std::string const &text)
{
	u32 sum = 0;
	for (char c : text)
		sum += u8(c);
	while (sum >= 0x100)
		sum -= 0xff;
	std::string const frame = util::string_format("@%02X%s%02X", text.size(), text, sum);
	send(reinterpret_cast<u8 const *>(frame.data()), frame.size());
}

void p911_sensor_device::received(u8 data)
{
	// commands of the game, in the same frames: logged until known
	if (data == '@')
		m_frame.clear();
	m_frame.push_back(char(data));
	if (m_frame.size() >= 3)
	{
		unsigned length = 0;
		if ((sscanf(m_frame.c_str() + 1, "%2x", &length) == 1) && (m_frame.size() == length + 5))
		{
			logerror("command %s\n", m_frame);
			m_frame.clear();
		}
	}
}

/*****************************************************************************

    World Combat IR gun board (game C22)

    Each rifle carries an IR sensor that sees the LEDs around the screen; the
    gun board reports where the two rifles of a cabinet side point,
    on UART B (odd parity), and holds CTS active while it is powered (the
    game only transmits while CTS is active). The game sends one-byte
    requests, bits 0-1 selecting the rifle; 0xe5 escapes (e5 e5 is a 0xe5).
    Each reply is followed by the complement of its byte sum, a 0xe5 in the
    reply or the sum being sent as e5 e5:
      04          02 (board present)
      0c, 14, 18  01
      10          status | 1
      08, 20      x1 y1 x2 y2 flags 75: where each rifle points (0-255,
                  mapped onto the screen by the game's calibration), flags
                  0x3f | 0x80 if rifle 1 points off the screen | 0x40 if
                  rifle 2 does

*****************************************************************************/

class wcombat_gun_board_device : public viper_serial_board_device
{
public:
	wcombat_gun_board_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock);

	auto cts_handler() { return m_cts.bind(); }

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

	virtual void received(u8 data) override;

private:
	void request(u8 command);
	void reply(u8 const *data, size_t length);

	devcb_write_line m_cts;
	required_ioport_array<8> m_aim;
	required_ioport m_cabinet;
	bool m_escape = false;
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(WCOMBAT_GUN_BOARD, wcombat_gun_board_device, wcombat_gun_board_device, "wcombat_gun_board", "World Combat IR gun board")

namespace {

wcombat_gun_board_device::wcombat_gun_board_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: viper_serial_board_device(mconfig, WCOMBAT_GUN_BOARD, tag, owner, clock, 55)
	, m_cts(*this)
	, m_aim(*this, "^AIM%u", 0U) // on the main board so the rifles are players 1 to 4
	, m_cabinet(*this, "^IN4")
{
}

void wcombat_gun_board_device::device_start()
{
	viper_serial_board_device::device_start();
	save_item(NAME(m_escape));
}

void wcombat_gun_board_device::device_reset()
{
	viper_serial_board_device::device_reset();
	set_data_frame(1, 8, PARITY_ODD, STOP_BITS_1);
	m_escape = false;
	m_cts(0);
}

void wcombat_gun_board_device::received(u8 data)
{
	if (!line_is_default())
		return;
	if (!m_escape && (data == 0xe5))
	{
		m_escape = true;
		return;
	}
	if (m_escape && (data != 0xe5))
		logerror("unknown escape %02x\n", data);
	m_escape = false;
	request(data);
}

void wcombat_gun_board_device::request(u8 command)
{
	// a linked cabinet's left board polls a second board for players 3 and 4
	int const board = command & 3;
	bool const linked = BIT(m_cabinet->read(), 4);
	if ((board > 1) || ((board == 1) && !linked))
	{
		logerror("request %02x for board %d\n", command, board);
		return;
	}

	switch (command & 0xfc)
	{
	case 0x04:
		{
			u8 const data[] = { 0x02 };
			reply(data, 1);
		}
		break;

	case 0x0c: case 0x14: case 0x18:
		{
			u8 const data[] = { 0x01 };
			reply(data, 1);
		}
		break;

	case 0x10:
		{
			u8 const data[] = { 0x01 };
			reply(data, 1);
		}
		break;

	case 0x08: case 0x20:
		{
			// a rifle pushed to the edge of its range points away from
			// the screen (to reload)
			u8 data[6] = { 0, 0, 0, 0, 0x3f, 0x75 };
			for (int rifle = 0; rifle < 2; rifle++)
			{
				// a lightgun spanning both screens of a linked cabinet
				// (0-511): each board's players aim at its own screen
				ioport_port &xport = *m_aim[board * 4 + rifle * 2];
				int x = xport.read();
				if (xport.fields().first()->maxval() > 0xff)
				{
					if (board == 0)
						x = std::min(x, 0xff);
					else
						x = (x >= 0x100) ? (x - 0x100) : 0x00;
				}
				u8 const y = m_aim[board * 4 + rifle * 2 + 1]->read();
				data[rifle * 2] = x;
				data[rifle * 2 + 1] = y;
				if ((x == 0x00) || (x == 0xff) || (y == 0x00) || (y == 0xff))
					data[4] |= 0x80 >> rifle;
			}
			reply(data, 6);
		}
		break;

	default:
		logerror("unknown request %02x\n", command);
		break;
	}
}

void wcombat_gun_board_device::reply(u8 const *data, size_t length)
{
	std::vector<u8> frame;
	u8 sum = 0;
	for (size_t i = 0; i < length; i++)
	{
		if (data[i] == 0xe5)
			frame.push_back(0xe5);
		frame.push_back(data[i]);
		sum += data[i];
	}
	u8 const check = ~sum;
	if (check == 0xe5)
		frame.push_back(0xe5);
	frame.push_back(check);
	send(frame.data(), frame.size());
}


/*****************************************************************************

    World Combat I/O board (linked cabinets, on the right board's UART B)

    A microcontroller board the right board of a 4 players cabinet talks to
    at divisor 18 (8N1), on an RS-485 line, so the game receives the bytes
    it sends before any reply. It sends "aa aa aa 55" many times (for the
    board to find the rate), "aa aa 00 00" (reset), then frames
      aa b1 node cmd len payload[len] sum
    where sum is the byte sum of b1 to the last payload byte; replies are
    aa b1 node cmd len data[len] sum, a 0xe5 being sent as e5 e5:
      00, 01, 03  1 status byte (0 = ready)
      02          16 bytes: the firmware version; the game uploads its own
                  firmware (command 04) when they differ from its copy
      47          lamps (payload 1 byte), no data
      49          16 bytes of inputs: 12-14 the rifles' option buttons,
                  shoulder and grip sensors (start buttons and triggers are
                  on the left board's inputs)
    TODO: inputs 0-11 and 15, what the 0x47 lamps are, the firmware upload

*****************************************************************************/

class wcombat_io_board_device : public viper_serial_board_device
{
public:
	wcombat_io_board_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock);

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

	virtual void received(u8 data) override;

public:
	void set_buttons_tag(const char *tag) { m_buttons.set_tag(tag); }

private:
	void request();
	void reply(u8 const *data, size_t length);

	optional_ioport m_buttons;
	std::vector<u8> m_frame;
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(WCOMBAT_IO_BOARD, wcombat_io_board_device, wcombat_io_board_device, "wcombat_io_board", "World Combat I/O board")

namespace {

wcombat_io_board_device::wcombat_io_board_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: viper_serial_board_device(mconfig, WCOMBAT_IO_BOARD, tag, owner, clock, 18)
	, m_buttons(*this, "^IOB") // on the main board so they belong to players 1 to 4
{
}

void wcombat_io_board_device::device_start()
{
	viper_serial_board_device::device_start();
	save_item(NAME(m_frame));
}

void wcombat_io_board_device::device_reset()
{
	viper_serial_board_device::device_reset();
	m_frame.clear();
}

void wcombat_io_board_device::received(u8 data)
{
	if (!line_is_default())
		return;

	// the RS-485 line: the game hears what it sends
	send(&data, 1);

	// frames start with 0xaa
	if (m_frame.empty() && (data != 0xaa))
		return;
	m_frame.push_back(data);

	if (m_frame.size() == 4)
	{
		// sync and reset are four bytes with no reply
		bool const sync = (m_frame[1] == 0xaa) && (m_frame[2] == 0xaa) && (m_frame[3] == 0x55);
		bool const reset = (m_frame[1] == 0xaa) && (m_frame[2] == 0x00) && (m_frame[3] == 0x00);
		if (sync || reset)
			m_frame.clear();
	}
	else if ((m_frame.size() > 5) && (m_frame.size() == 6 + size_t(m_frame[4])))
	{
		request();
		m_frame.clear();
	}
	else if (m_frame.size() > 0x20)
	{
		m_frame.clear();
	}
}

void wcombat_io_board_device::request()
{
	u8 const command = m_frame[3];
	switch (command)
	{
	case 0x00: case 0x01: case 0x03:
		{
			u8 const data[] = { 0x00 };
			reply(data, 1);
		}
		break;

	case 0x02:
		{
			// the firmware the game carries (it ignores byte 4)
			u8 const data[] = { 0x00, 0x00, 0x06, 0x01, 0x00, 0x01, 0x00, 0x00, 'C', '2', '2', 'D', 0x00, 0x00, 0x06, 0x01 };
			reply(data, sizeof(data));
		}
		break;

	case 0x47:
		reply(nullptr, 0);
		break;

	case 0x49:
		{
			// bytes 12 to 14: rifle option buttons, shoulder and "sense"
			// sensors, active low, bit 3 for player 1 to bit 0 for player 4
			u32 const buttons = m_buttons.read_safe(0xffffff);
			u8 data[16] = { };
			data[12] = buttons;
			data[13] = buttons >> 8;
			data[14] = buttons >> 16;
			reply(data, sizeof(data));
		}
		break;

	default:
		logerror("unknown command %02x\n", command);
		break;
	}
}

void wcombat_io_board_device::reply(u8 const *data, size_t length)
{
	u8 raw[6 + 16];
	raw[0] = 0xaa;
	raw[1] = m_frame[1];
	raw[2] = m_frame[2];
	raw[3] = m_frame[3];
	raw[4] = length;
	std::copy_n(data, length, &raw[5]);
	u8 sum = 0;
	for (size_t i = 1; i < 5 + length; i++)
		sum += raw[i];
	raw[5 + length] = sum;

	std::vector<u8> frame;
	for (size_t i = 0; i < 6 + length; i++)
	{
		if ((i > 0) && (raw[i] == 0xe5))
			frame.push_back(0xe5);
		frame.push_back(raw[i]);
	}
	send(frame.data(), frame.size());
}

/*****************************************************************************

    Mahjong Fight Club cabinet I/O board (game C09), WIP

    The cabinets are touch terminals of a center monitor (the mahjong
    server).  UART B (RS-485, divisor 18, 8N1) goes to the cabinet's I/O
    board MCU, which relays to the center; the game only transmits while
    CTS is active.  Same bus as the World Combat I/O board: "aa aa aa 55"
    syncs and "aa aa 00 00" resets (sent back by the node), then frames
      aa bus node cmd len data[len] sum
    (sum of bus to the last data byte), the reply being a frame of the same
    form, 0xe5 sent as e5 e5.  Bus 0xaa is the board's loader (02 16-byte
    version, 03 status, 04 firmware upload, ff resend the last reply),
    bus 0x00 its commands (30, 32 n acknowledged with n, 36, 38 with 21
    bytes, likely a message to the center, 40, 47 lamps, 12, 14, 18, 1e).
    TODO: the commands' replies and the center protocol behind them; the
    game still waits for the center monitor.  The touchscreen (Elo SmartSet)
    on UART A is not emulated either.

*****************************************************************************/

class mfightc_center_device : public viper_serial_board_device
{
public:
	mfightc_center_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock = 0);

	auto cts_handler() { return m_cts.bind(); }

protected:
	virtual void device_start() override ATTR_COLD;
	virtual void device_reset() override ATTR_COLD;

	virtual void received(u8 data) override;

private:
	void request();
	void reply(u8 const *data, size_t length);
	TIMER_CALLBACK_MEMBER(reply_now);

	devcb_write_line m_cts;
	emu_timer *m_reply_timer = nullptr;
	std::vector<u8> m_frame;
	std::vector<u8> m_reply;
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(MFIGHTC_CENTER, mfightc_center_device, mfightc_center_device, "mfightc_center", "Mahjong Fight Club I/O board")

namespace {

mfightc_center_device::mfightc_center_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: viper_serial_board_device(mconfig, MFIGHTC_CENTER, tag, owner, clock, 18)
	, m_cts(*this)
{
}

void mfightc_center_device::device_start()
{
	viper_serial_board_device::device_start();
	m_reply_timer = timer_alloc(FUNC(mfightc_center_device::reply_now), this);
	save_item(NAME(m_frame));
	save_item(NAME(m_reply));
}

TIMER_CALLBACK_MEMBER(mfightc_center_device::reply_now)
{
	send(m_reply.data(), m_reply.size());
	m_reply.clear();
}

void mfightc_center_device::device_reset()
{
	viper_serial_board_device::device_reset();
	m_cts(0);
}

void mfightc_center_device::received(u8 data)
{
	if (!line_is_default())
		return;

	if (m_frame.empty() && (data != 0xaa))
		return;
	m_frame.push_back(data);
	if (m_frame.size() == 4)
	{
		// sync and reset: the node sends them back
		bool const sync = (m_frame[1] == 0xaa) && (m_frame[2] == 0xaa) && (m_frame[3] == 0x55);
		bool const reset = (m_frame[1] == 0xaa) && (m_frame[2] == 0x00) && (m_frame[3] == 0x00);
		if (sync || reset)
		{
			send(m_frame.data(), m_frame.size());
			m_frame.clear();
		}
	}
	else if ((m_frame.size() > 5) && (m_frame.size() == 6 + size_t(m_frame[4])))
	{
		request();
		m_frame.clear();
	}
	else if (m_frame.size() > 0x200)
		m_frame.clear();
}

void mfightc_center_device::request()
{
	u8 const bus = m_frame[1], node = m_frame[2], cmd = m_frame[3];
	static u8 const zero[16] = {};
	if (bus == 0xaa)
	{
		switch (cmd)
		{
		case 0xfe: reply(zero, 0); break;               // broadcast
		case 0xff: reply(zero, 0); break;               // resend the last reply (TODO)
		case 0x02: reply(zero, 16); break;              // version
		default: reply(zero, 1); break;                 // status
		}
	}
	else if (cmd == 0x30)
		reply(zero, 0);
	else if (m_frame[4] == 1)
		reply(&m_frame[5], 1);              // acknowledges with its parameter
	else
		reply(zero, 1);
	(void)node;
}

void mfightc_center_device::reply(u8 const *data, size_t length)
{
	std::vector<u8> raw = { 0xaa, m_frame[1], m_frame[2], m_frame[3], u8(length) };
	raw.insert(raw.end(), data, data + length);
	u8 sum = 0;
	for (size_t i = 1; i < raw.size(); i++)
		sum += raw[i];
	raw.push_back(sum);
	std::vector<u8> frame;
	for (size_t i = 0; i < raw.size(); i++)
	{
		if ((i > 0) && (raw[i] == 0xe5))
			frame.push_back(0xe5);
		frame.push_back(raw[i]);
	}
	m_reply = frame;
	m_reply_timer->adjust(attotime::from_usec(200));
}

} // anonymous namespace

viper_voodoo3_pci_device::viper_voodoo3_pci_device(const machine_config &mconfig, const char *tag, device_t *owner, uint32_t clock)
	: pci_device(mconfig, VIPER_VOODOO3_PCI, tag, owner, clock)
{
}

void viper_voodoo3_pci_device::device_start()
{
	pci_device::device_start();

	std::fill(std::begin(m_regs), std::end(m_regs), 0);
	save_item(NAME(m_regs));
}

void viper_voodoo3_pci_device::config_map(address_map &map)
{
	map(0x00, 0xff).rw(FUNC(viper_voodoo3_pci_device::reg_r), FUNC(viper_voodoo3_pci_device::reg_w));
}

uint32_t viper_voodoo3_pci_device::reg_r(offs_t offset)
{
	const int reg = offset * 4;
	switch (reg)
	{
		case 0x00:      // PCI Vendor ID (0x121a = 3dfx), Device ID (0x0005 = Voodoo 3)
			return 0x0005121a;
		case 0x08:      // Device class code
			return 0x03000000;
		case 0x10:      // memBaseAddr0
			return m_regs[0x10/4];
		case 0x14:      // memBaseAddr1
			return m_regs[0x14/4];
		case 0x18:      // memBaseAddr1
			return m_regs[0x18/4];
		case 0x40:      // fabId
			return m_regs[0x40/4];
		case 0x50:      // cfgScratch
			return m_regs[0x50/4];

		default:
			throw emu_fatalerror("voodoo3_pci_r: %08X at %s\n", reg, machine().describe_context());
	}
}

void viper_voodoo3_pci_device::reg_w(offs_t offset, uint32_t data)
{
//  printf("voodoo3_pci_w: %08X, %08X\n", reg, data);

	const int reg = offset * 4;
	switch (reg)
	{
		case 0x04:      // Command register
			m_regs[0x04/4] = data;
			break;
		case 0x10:      // memBaseAddr0
			if (data == 0xffffffff)
			{
				m_regs[0x10/4] = 0xfe000000;
			}
			else
			{
				m_regs[0x10/4] = data;
			}
			break;
		case 0x14:      // memBaseAddr1
			if (data == 0xffffffff)
			{
				m_regs[0x14/4] = 0xfe000008;
			}
			else
			{
				m_regs[0x14/4] = data;
			}
			break;
		case 0x18:      // ioBaseAddr
			if (data == 0xffffffff)
			{
				m_regs[0x18/4] = 0xffffff01;
			}
			else
			{
				m_regs[0x18/4] = data;
			}
			break;
		case 0x3c:      // InterruptLine
			break;
		case 0x40:      // fabId
			m_regs[0x40/4] = data;
			break;
		case 0x50:      // cfgScratch
			m_regs[0x50/4] = data;
			break;

		default:
			throw emu_fatalerror("voodoo3_pci_w: %08X, %08X at %s\n", data, reg, machine().describe_context());
	}
}

#define PCI_CLOCK           (XTAL(33'868'800))
#define SDRAM_CLOCK         (PCI_CLOCK * 3) // Main SDRAMs run at 100 MHz
#define TIMER_CLOCK         (SDRAM_CLOCK / 8)

namespace {

// the board runs as the whole machine (viper_state, most games) or as a
// device (the two boards of a World Combat linked cabinet)
class viper_driver_base : public driver_device
{
protected:
	viper_driver_base(const machine_config &mconfig, device_type type, const char *tag)
		: driver_device(mconfig, type, tag)
	{
	}

	virtual void board_start() = 0;
	virtual void board_reset() = 0;

	virtual void machine_start() override ATTR_COLD { board_start(); }
	virtual void machine_reset() override ATTR_COLD { board_reset(); }
};

class viper_device_base : public device_t
{
protected:
	viper_device_base(const machine_config &mconfig, device_type type, const char *tag, device_t *owner, u32 clock)
		: device_t(mconfig, type, tag, owner, clock)
	{
	}

	virtual void board_init() = 0;
	virtual void board_start() = 0;
	virtual void board_reset() = 0;

	virtual void device_start() override ATTR_COLD
	{
		// like a driver, start once the rest of the board has
		for (device_t &test : device_enumerator(*this))
			if ((&test != this) && !test.started())
				throw device_missing_dependencies();
		board_init();
		board_start();
	}

	virtual void device_reset_after_children() override { board_reset(); }
};

template <typename Base>
class viper_board : public Base
{
public:
	using Base::machine;
	using Base::logerror;
	using Base::subdevice;
	using Base::memregion;
	using Base::save_item;
	using Base::timer_alloc;
	using Base::tag;

	template <typename... T>
	viper_board(T &&... args)
		: Base(std::forward<T>(args)...),
		m_voodoo(*this, "voodoo"),
		m_maincpu(*this, "maincpu"),
		m_screen(*this, "screen"),
		m_duart_com(*this, "duart_com"),
		m_lanc(*this, "lanc"),
		m_ata(*this, "ata"),
		m_pcihost(*this, "pci:00.0"),
		m_ds2430(*this, "ds2430"),
		m_ds2430_ext(*this, "ds2430_ext"),
		m_workram(*this, "workram"),
		m_io_ports(*this, "IN%u", 0U),
		m_analog_input(*this, "AN%u", 0U),
		m_glove(*this, "GLOVE%u", 0U),
		m_gun_input(*this, "GUN%u", 0U),
		m_io_ppp_sensors(*this, "SENSOR%u", 1U),
		m_dmadac(*this, { "dacr", "dacl" }),
		m_rifle_x(*this, "RIFLE_X"),
		m_rifle_y(*this, "RIFLE_Y"),
		m_p911_sensor(*this, "sensor"),
		m_p911_body(*this, "body_sensor"),
		m_wcombat_gun(*this, "gun_board"),
		m_wcombat_io(*this, "io_board"),
		m_mfightc_center(*this, "center"),
		m_pad_adc(*this, "pad_adc"),
		m_pads(*this, "PADS")
	{
	}

	void viper(machine_config &config) ATTR_COLD;
	void viper_ppp(machine_config &config) ATTR_COLD;
	void viper_omz(machine_config &config) ATTR_COLD;
	void viper_fullbody(machine_config &config) ATTR_COLD;
	template <u8 Region> void viper_p911(machine_config &config) ATTR_COLD;
	void viper_wcombat(machine_config &config) ATTR_COLD;
	void viper_boxing(machine_config &config) ATTR_COLD;
	void viper_mfightc(machine_config &config) ATTR_COLD;
	template <u8 Region> void viper_p9112(machine_config &config) ATTR_COLD;

	void init_viper() ATTR_COLD;
	void init_vipercf() ATTR_COLD;
	void init_viperhd() ATTR_COLD;

	int ds2430_combined_r();

protected:
	virtual void board_start() override ATTR_COLD;
	virtual void board_reset() override ATTR_COLD;

	virtual uint32_t screen_update(screen_device &screen, bitmap_rgb32 &bitmap, const rectangle &cliprect);

	required_device<voodoo_3_device> m_voodoo;

	void mpc8240_soc_map(address_map &map) ATTR_COLD;

	void unk2_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint64_t voodoo3_io_r(offs_t offset, uint64_t mem_mask = ~0);
	void voodoo3_io_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint64_t voodoo3_r(offs_t offset, uint64_t mem_mask = ~0);
	void voodoo3_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint64_t voodoo3_lfb_r(offs_t offset, uint64_t mem_mask = ~0);
	void voodoo3_lfb_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint8_t input_r(offs_t offset);
	void output_w(offs_t offset, uint8_t data);
	uint8_t ds2430_r();
	void ds2430_w(uint8_t data = 0);
	uint8_t ds2430_ext_r();
	void ds2430_ext_w(uint8_t data = 0);
	void unk1a_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	void unk1b_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);

	uint64_t cf_card_data_r(offs_t offset, uint64_t mem_mask = ~0);
	void cf_card_data_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint64_t cf_card_r(offs_t offset, uint64_t mem_mask = ~0);
	void cf_card_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint64_t ata_r(offs_t offset, uint64_t mem_mask = ~0);
	void ata_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);
	uint64_t unk_serial_r(offs_t offset, uint64_t mem_mask = ~0);
	void unk_serial_w(offs_t offset, uint64_t data, uint64_t mem_mask = ~0);

	uint16_t ppp_sensor_r(offs_t offset);

	void lanc_int(int state);
	void uart_int(int state);

	void voodoo_vblank(int state);
	void voodoo_pciint(int state);

	void viper_map(address_map &map) ATTR_COLD;
	void viper_ppp_map(address_map &map) ATTR_COLD;
	void viper_serial_boards_map(address_map &map) ATTR_COLD;
	void wcombat_map(address_map &map) ATTR_COLD;
	void omz3d_map(address_map &map) ATTR_COLD;

	TIMER_CALLBACK_MEMBER(epic_global_timer_callback);
	TIMER_CALLBACK_MEMBER(i2c_timer_callback);

	int m_cf_card_ide = 0;
	int m_unk_serial_bit_w = 0;
	uint16_t m_unk_serial_cmd = 0U;
	uint16_t m_unk_serial_data = 0U;
	uint16_t m_unk_serial_data_r = 0U;
	uint8_t m_unk_serial_regs[0x80]{};
	uint32_t m_sound_buffer_offset = 0U;
	bool m_sound_irq_enabled = false;

	TIMER_DEVICE_CALLBACK_MEMBER(sound_timer_callback);

	// mame3d -widescreen on Thrill Drive 2, GTI Club 2 and Xtrial Racing: the
	// camera setup of the game is patched to multiply the horizontal tangent of the field
	// of view by the widening, and the screen is shown at 16:9 (an
	// anamorphic frame)
	void widescreen_start() ATTR_COLD;
	void widescreen_update();
	std::unique_ptr<hires3d_output> m_widescreen;
	enum class widescreen_game { THRILLD2, GTICLUB2, XTRIAL };
	widescreen_game m_widescreen_game = widescreen_game::THRILLD2;
	std::vector<uint32_t> m_widescreen_sites;
	int m_widescreen_wait = 0;

	// MPC8240 EPIC, to be device-ified
	enum
	{
		MPC8240_IRQ0 = 0,
		MPC8240_IRQ1,
		MPC8240_IRQ2,
		MPC8240_IRQ3,
		MPC8240_IRQ4,
		MPC8240_IRQ5,
		MPC8240_IRQ6,
		MPC8240_IRQ7,
		MPC8240_IRQ8,
		MPC8240_IRQ9 ,
		MPC8240_IRQ10,
		MPC8240_IRQ11,
		MPC8240_IRQ12,
		MPC8240_IRQ13,
		MPC8240_IRQ14,
		MPC8240_IRQ15,
		MPC8240_I2C_IRQ,
		MPC8240_DMA0_IRQ,
		MPC8240_DMA1_IRQ,
		MPC8240_MSG_IRQ,
		MPC8240_GTIMER0_IRQ,
		MPC8240_GTIMER1_IRQ,
		MPC8240_GTIMER2_IRQ,
		MPC8240_GTIMER3_IRQ,
		MPC8240_NUM_INTERRUPTS
	};

	enum
	{
		I2C_STATE_ADDRESS_CYCLE = 1,
		I2C_STATE_DATA_TRANSFER
	};

	struct MPC8240_IRQ
	{
		uint32_t vector = 0U;
		int priority = 0;
		int destination = 0;
		int active = 0;
		int pending = 0;
		int mask = 0;
	};

	struct MPC8240_GLOBAL_TIMER
	{
		uint32_t base_count = 0U;
		int enable = 0;
		emu_timer *timer = nullptr;
	};

	struct MPC8240_EPIC
	{
		uint32_t iack = 0U;
		uint32_t eicr = 0U;
		uint32_t svr = 0U;

		uint8_t pctpr = 0x0U;

		int active_irq = 0;

		MPC8240_IRQ irq[MPC8240_NUM_INTERRUPTS];

		MPC8240_GLOBAL_TIMER global_timer[4];
	};

	MPC8240_EPIC m_epic{};

	void epic_update_interrupts();
	void mpc8240_interrupt(int irq);
	void mpc8240_epic_init() ATTR_COLD;
	void mpc8240_epic_reset() ATTR_COLD;

	struct MPC8240_I2C {
		uint8_t adr = 0U;
		int fdr = 0, dffsr = 0;
		uint8_t cr = 0U;
		uint8_t sr = 0U;
		int state = 0;
		uint8_t addr_latch = 0U;
		bool rw = 0;
		emu_timer *timer = nullptr;
	};

	MPC8240_I2C m_i2c;
	uint8_t i2cdr_r(offs_t offset);
	void i2cdr_w(offs_t offset, uint8_t data);

	required_device<ppc_device> m_maincpu;
	required_device<screen_device> m_screen;
	required_device<pc16552_device> m_duart_com;
	required_device<k056230_device> m_lanc;
	required_device<ata_interface_device> m_ata;
	required_device<viper_host_device> m_pcihost;
	required_device<ds2430a_device> m_ds2430;
	optional_device<ds2430a_device> m_ds2430_ext;
	required_shared_ptr<uint64_t> m_workram;
	required_ioport_array<8> m_io_ports;
	required_ioport_array<4> m_analog_input;
	optional_ioport_array<6> m_glove;
	required_ioport_array<4> m_gun_input;
	optional_ioport_array<4> m_io_ppp_sensors;
	required_device_array<dmadac_sound_device, 2> m_dmadac;

protected:
	// Silent Scope rifle: its two potentiometers through an ADC12138, whose
	// serial lines are bits of 0xffe20000 (writes) and 0xffe28000 (reads)
	optional_ioport m_rifle_x;
	optional_ioport m_rifle_y;

	// Police 911: the sensor board on UART A, which follows the line
	// settings the game gives it
	optional_device<p911_sensor_device> m_p911_sensor;
	optional_device<p911_body_sensor_device> m_p911_body;
	optional_device<wcombat_gun_board_device> m_wcombat_gun;
	optional_device<wcombat_io_board_device> m_wcombat_io;
	optional_device<mfightc_center_device> m_mfightc_center;

	// Boxing Mania: the punch and head pads through an ADC0838, bit-banged
	// by the game at 0xffe28010 (bit 7 clock, 6 /CS, 5 data in) and
	// 0xffe28018 (bit 7 data out)
	optional_device<adc0838_device> m_pad_adc;
	optional_ioport m_pads;
	u8 m_pad_drive = 0;
	u8 m_pad_drive_raw = 0;
	double m_pad_level[4]{};
	attotime m_pad_time;
	void pad_adc_w(u8 data);
	u8 pad_adc_r();
	void pad_drive_w(u8 data);
	double pad_adc_input(u8 input);
	void boxing_map(address_map &map) ATTR_COLD;
	u8 m_com_lcr[2]{};
	u16 m_com_divisor[2]{};
	void serial_boards_duart_w(offs_t offset, u8 data);
	struct rifle_adc_state
	{
		u8 selected = 0;
		u8 di = 0;
		u8 sclk = 0;
		u8 dout = 0;
		u8 ready = 1;
		u8 instruction = 0;
		u8 instruction_bits = 0;
		u8 output_bits = 0;
		u16 output = 0;
	} m_rifle_adc;
	bool m_rifle_dtr_clock = false;
	void rifle_adc_w(u8 data);
	void rifle_adc_clock(u8 sclk);
	void rifle_dtr_w(int state);
	u8 rifle_adc_r();
	void rifle_adc_decode();
	u16 rifle_adc_channel(int channel);
};

using viper_state = viper_board<viper_driver_base>;

class viper_subscreen_state : public viper_state
{
public:
	viper_subscreen_state(const machine_config &mconfig, device_type type, const char *tag)
		: viper_state(mconfig, type, tag)
		, m_scope_view(*this, "SCOPE")
		, m_scope_config(*this, "SCOPE_CFG")
	{}

protected:
	virtual uint32_t screen_update(screen_device &screen, bitmap_rgb32 &bitmap, const rectangle &cliprect) override;
	virtual void video_start() override ATTR_COLD;
private:
	std::unique_ptr<bitmap_rgb32> m_voodoo_buf;
	std::unique_ptr<bitmap_rgb32> m_ttl_buf;

	// Silent Scope: the picture of the scope's own screen (the TV out),
	// drawn as a lens over the main screen where the rifle aims
	optional_ioport m_scope_view;
	optional_ioport m_scope_config;
	bitmap_rgb32 m_scope_frame;
	bool m_scope_valid = false;
	bool scope_shown();
	void draw_scope(bitmap_rgb32 &dest, const rectangle &clip, const rectangle &visarea, s32 originx, s32 originy, float scale);
};


// a Viper board as a device, for machines made of several boards
class viper_board_device : public viper_board<viper_device_base>
{
public:
	using config_func = void (viper_board<viper_device_base>::*)(machine_config &);
	using init_func = void (viper_board<viper_device_base>::*)();

	// the machine configuration, game init and inputs of the board, the
	// LANC it is linked to instead of the network, and (World Combat) the
	// rifle buttons its I/O board reads, if they are on another board
	viper_board_device(const machine_config &mconfig, const char *tag, device_t *owner,
			config_func config, init_func init, ioport_constructor ports,
			const char *lanc_peer = nullptr, const char *io_buttons = nullptr);
	viper_board_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock = 0);

protected:
	virtual void device_add_mconfig(machine_config &config) override ATTR_COLD;
	virtual ioport_constructor device_input_ports() const override ATTR_COLD { return m_ports; }
	virtual void board_init() override ATTR_COLD { (this->*m_init)(); }

private:
	config_func m_config = nullptr;
	init_func m_init = nullptr;
	ioport_constructor m_ports = nullptr;
	const char *m_lanc_peer = nullptr;
	const char *m_io_buttons = nullptr;
};

} // anonymous namespace

DEFINE_DEVICE_TYPE_PRIVATE(VIPER_BOARD, viper_board_device, viper_board_device, "viper_board", "Konami Viper board")

namespace {

viper_board_device::viper_board_device(const machine_config &mconfig, const char *tag, device_t *owner,
		config_func config, init_func init, ioport_constructor ports, const char *lanc_peer, const char *io_buttons)
	: viper_board(mconfig, VIPER_BOARD, tag, owner, 0)
{
	m_config = config;
	m_init = init;
	m_ports = ports;
	m_lanc_peer = lanc_peer;
	m_io_buttons = io_buttons;
}

viper_board_device::viper_board_device(const machine_config &mconfig, const char *tag, device_t *owner, u32 clock)
	: viper_board(mconfig, VIPER_BOARD, tag, owner, clock)
{
	// a bare board (device validation)
	m_config = &viper_board_device::viper;
	m_init = &viper_board_device::init_viper;
}

void viper_board_device::device_add_mconfig(machine_config &config)
{
	(this->*m_config)(config);
	if (m_lanc_peer)
		m_lanc->set_peer(m_lanc_peer);
	if (m_io_buttons && m_wcombat_io)
		m_wcombat_io->set_buttons_tag(m_io_buttons);
}


// World Combat linked cabinet: two boards, each with its screen and pair of
// players, joined by their LANCs (the GMC22-PWB(L) board) in one machine
class viper_link_state : public driver_device
{
public:
	viper_link_state(const machine_config &mconfig, device_type type, const char *tag)
		: driver_device(mconfig, type, tag)
		, m_board(*this, { "lboard", "rboard" })
	{
	}

	void wcombat_link(machine_config &config) ATTR_COLD;

private:
	required_device_array<viper_board_device, 2> m_board;
};

template <typename Base>
uint32_t viper_board<Base>::screen_update(screen_device &screen, bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	return m_voodoo->update(bitmap, cliprect) ? 0 : UPDATE_HAS_NOT_CHANGED;
}

void viper_subscreen_state::video_start()
{
	m_voodoo_buf = std::make_unique<bitmap_rgb32>(1024, 1024);
	m_ttl_buf = std::make_unique<bitmap_rgb32>(1024, 1024);
}

// TODO: multiscreen games enables TV out in Voodoo core specifically for these games,
// then drives what to actually draw thru overlay regs.
// [:voodoo] ':maincpu' (000205C8):internal_io_w(vidInFormat) = 00008000 & FFFFFFFF
// sscopex (sub screen 320x240, current m_ttl_buf cuts off picture)
// [:voodoo] ':maincpu' (0002A424):internal_io_w(vidOverlayStartCoords) = 00000000 & FFFFFFFF
// [:voodoo] ':maincpu' (0002A424):internal_io_w(vidOverlayEndScreenCoord) = 0017F3FF & FFFFFFFF
// [:voodoo] ':maincpu' (0002A424):internal_io_w(vidOverlayDudxOffsetSrcWidth) = 20000000 & FFFFFFFF
// [:voodoo] ':maincpu' (0002A424):internal_io_w(vidDesktopOverlayStride) = 00080008 & FFFFFFFF
// [:voodoo] ':maincpu' (000200DC):internal_io_w(vidOverlayStartCoords) = 0000004E & FFFFFFFF
// [:voodoo] ':maincpu' (000200DC):internal_io_w(vidOverlayEndScreenCoord) = 000FF289 & FFFFFFFF
// [:voodoo] ':maincpu' (000200DC):internal_io_w(vidOverlayDudxOffsetSrcWidth) = 11E00000 & FFFFFFFF
// [:voodoo] ':maincpu' (000200DC):internal_io_w(vidDesktopOverlayStride) = 00050008 & FFFFFFFF
// mocapglf (sub screen 512x384, ROT90 like main)
// [:voodoo] ':maincpu' (0102A4AC):internal_io_w(vidOverlayStartCoords) = 00000000 & FFFFFFFF
// [:voodoo] ':maincpu' (0102A4AC):internal_io_w(vidOverlayEndScreenCoord) = 0017F3FF & FFFFFFFF
// [:voodoo] ':maincpu' (0102A4AC):internal_io_w(vidOverlayDudxOffsetSrcWidth) = 20000000 & FFFFFFFF
// [:voodoo] ':maincpu' (0102A4AC):internal_io_w(vidDesktopOverlayStride) = 00080008 & FFFFFFFF
// [:voodoo] ':maincpu' (010200DC):internal_io_w(vidOverlayStartCoords) = 00000000 & FFFFFFFF
// [:voodoo] ':maincpu' (010200DC):internal_io_w(vidOverlayEndScreenCoord) = 0017F3FF & FFFFFFFF
// [:voodoo] ':maincpu' (010200DC):internal_io_w(vidOverlayDudxOffsetSrcWidth) = 20000000 & FFFFFFFF
// [:voodoo] ':maincpu' (010200DC):internal_io_w(vidDesktopOverlayStride) = 00080008 & FFFFFFFF
// Stereo video seems disabled (no writes to rightOverlayBuf) so a 30 Hz TTL demuxer may still be
// used here.

// TODO: we need to read the secondary TV out for nothing atm, otherwise sscopefh (at least) will hang (???)
uint32_t viper_subscreen_state::screen_update(screen_device &screen, bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	// the frames in between show the TV out (the scope's own screen), with
	// the overlay at another stride: drawing them as the main screen, even
	// unseen, would replace the -hires3d frame, which the display then shows
	// every other frame; Silent Scope keeps the picture for the lens over the
	// main screen
	bool const shown = scope_shown();
	if (!m_voodoo->overlay_is_desktop())
	{
		if (shown && (cliprect.max_y == screen.visible_area().max_y))
			m_scope_valid = m_voodoo->overlay_frame(m_scope_frame);
		return UPDATE_HAS_NOT_CHANGED;
	}
	m_voodoo->update(*m_voodoo_buf, cliprect);
	copybitmap(bitmap, *m_voodoo_buf, 0, 0, cliprect.min_x, cliprect.min_y, cliprect);

	if (shown && m_scope_valid)
	{
		draw_scope(bitmap, cliprect, screen.visible_area(), 0, 0, 1.0f);
		// -hires3d: over the high-resolution frame too, at its resolution
		hires3d_output *const hires = m_voodoo->hires();
		if (hires)
		{
			rectangle const hclip = hires->scaled(cliprect);
			rectangle const origin = hires->scaled(rectangle(0, 0, 0, 0));
			draw_scope(hires->frame_bitmap(), hclip, screen.visible_area(), origin.min_x, origin.min_y, float(hires->scale()));
		}
	}
	return 0;
}


/*
    Silent Scope: the player looks through the rifle's scope, a small
    screen fed by the TV out, which the game alternates with the main screen
    (overlay_frame() gives it). As in other emulators of the cabinet, it is
    drawn as a round lens centred where the rifle aims, while the View Scope
    button is held (or always, or never: Scope View setting).
*/

bool viper_subscreen_state::scope_shown()
{
	if (!m_rifle_x.found() || !m_scope_view.found() || !m_scope_config.found())
		return false;
	switch (m_scope_config->read() & 3)
	{
		case 0: return BIT(m_scope_view->read(), 0);    // while held
		case 1: return true;                            // always
		default: return false;
	}
}

void viper_subscreen_state::draw_scope(bitmap_rgb32 &dest, const rectangle &clip, const rectangle &visarea, s32 originx, s32 originy, float scale)
{
	// the lens in the scope's picture (286 x 256, it is round on the scope's
	// screen, whose pixels are taller)
	s32 const sw = m_scope_frame.width(), sh = m_scope_frame.height();
	float const lens_cx = sw * (142.5f / 286.0f), lens_cy = sh * (138.5f / 256.0f);
	float const lens_rx = sw * (120.0f / 286.0f), lens_ry = sh * (105.0f / 256.0f);

	// on the main screen: centred on the aim, about half the screen high
	float const aimx = (m_rifle_x->read() & 0x7ff) * (visarea.width() / 2047.0f);
	float const aimy = (m_rifle_y->read() & 0x7ff) * (visarea.height() / 2047.0f);
	float const radius = visarea.height() * 0.26f * scale;
	float const cx = originx + aimx * scale, cy = originy + aimy * scale;

	s32 const top = std::max<s32>(clip.min_y, s32(cy - radius));
	s32 const bottom = std::min<s32>(clip.max_y, s32(cy + radius));
	s32 const left = std::max<s32>(clip.min_x, s32(cx - radius));
	s32 const right = std::min<s32>(clip.max_x, s32(cx + radius));
	float const r2 = radius * radius;
	float const edge2 = (radius - 1.5f * scale) * (radius - 1.5f * scale);
	for (s32 y = top; y <= bottom; y++)
	{
		u32 *const row = &dest.pix(y);
		float const dy = (y + 0.5f) - cy;
		for (s32 x = left; x <= right; x++)
		{
			float const dx = (x + 0.5f) - cx;
			float const d2 = dx * dx + dy * dy;
			if (d2 > r2)
				continue;
			if (d2 > edge2)
			{
				row[x] = rgb_t::black();    // the rim
				continue;
			}
			s32 const sx = std::clamp<s32>(s32(lens_cx + dx / radius * lens_rx), 0, sw - 1);
			s32 const sy = std::clamp<s32>(s32(lens_cy + dy / radius * lens_ry), 0, sh - 1);
			row[x] = m_scope_frame.pix(sy, sx) | 0xff000000;
		}
	}
}

static inline uint64_t read64be_with_32sle_device_handler(read32s_delegate handler, offs_t offset, uint64_t mem_mask)
{
	mem_mask = swapendian_int64(mem_mask);
	uint64_t result = 0;
	if (ACCESSING_BITS_0_31)
		result = (uint64_t)(handler)(offset * 2, mem_mask & 0xffffffff);
	if (ACCESSING_BITS_32_63)
		result |= (uint64_t)(handler)(offset * 2 + 1, mem_mask >> 32) << 32;
	return swapendian_int64(result);
}


static inline void write64be_with_32sle_device_handler(write32s_delegate handler, offs_t offset, uint64_t data, uint64_t mem_mask)
{
	data = swapendian_int64(data);
	mem_mask = swapendian_int64(mem_mask);
	if (ACCESSING_BITS_0_31)
		handler(offset * 2, data & 0xffffffff, mem_mask & 0xffffffff);
	if (ACCESSING_BITS_32_63)
		handler(offset * 2 + 1, data >> 32, mem_mask >> 32);
}

/*****************************************************************************/
// MPC8240 Embedded Programmable Interrupt Controller (EPIC)

// TODO: timing calculation, comes from fdr / dffsr
// most if not all games in the driver sets fdr = 0x27 = 512, dffsr = 0x21
#define I2C_TIMER_FREQ (SDRAM_CLOCK / 512) / 10

template <typename Base>
uint8_t viper_board<Base>::i2cdr_r(offs_t offset)
{
	u8 res = 0;
	if (m_i2c.cr & 0x80 && !machine().side_effects_disabled())     // only do anything if the I2C module is enabled
	{
		if (m_i2c.state == I2C_STATE_ADDRESS_CYCLE)
		{
			LOGI2C("I2C address cycle read\n");

			m_i2c.state = I2C_STATE_DATA_TRANSFER;

			m_i2c.timer->adjust(attotime::from_hz(I2C_TIMER_FREQ));
		}
		else if (m_i2c.state == I2C_STATE_DATA_TRANSFER)
		{
			LOGI2C("I2C data read\n");

			m_i2c.state = I2C_STATE_ADDRESS_CYCLE;

			// set transfer complete in status register
			m_i2c.sr |= 0x80;

			if (m_i2c.rw)
			{
				if ((m_i2c.addr_latch & 0xf0) == 0x10 && m_glove[0])
				{
					// Mocap Boxing gloves: six sensors on the ADC differential
					// pairs, 0 at rest.  The game reads CH(2n) - CH(2n + 1) and
					// when that is 0 (negative) flips ODD/SIGN for the other
					// polarity, giving a 9-bit 0x100 +/- reading.  Pairs 0 and 2
					// are the front/back sensors (glove test 1ch, 3ch); pairs 1
					// and 3 go through a multiplexer switched by 0xffe20000,
					// which the game flips every frame: the side sensors with 3
					// written (2ch-H, 4ch-H), the vertical ones with 0 (-L).
					static const u8 axis[2][4] = { { 0, 4, 2, 5 }, { 0, 1, 2, 3 } };
					u8 const pair = m_i2c.addr_latch & 3;
					if (!BIT(m_i2c.addr_latch, 3))
					{
						s32 const diff = (s32(m_glove[axis[(m_pad_drive_raw & 3) ? 1 : 0][pair]]->read()) - 0x80) * 2;
						res = std::clamp<s32>(BIT(m_i2c.addr_latch, 2) ? -diff : diff, 0, 0xff);
					}
				}
				else if ((m_i2c.addr_latch & 0xf0) == 0x10)
				{
					// TODO: hackish direct read
					// What should really happen here is that i2c initiates a transfer with
					// connected devices in serial form, cycling thru the various devices.
					// The hard part is to drive the adc (which has 4 write and 2 read lines)
					// with only sda/scl, and assuming it is really adc and the Guru note doesn't
					// refer to boxingm instead.

					// 0x1c: voltage, assume 5v
					if (m_i2c.addr_latch == 0x1c)
						return 0x80;
					if (!BIT(m_i2c.addr_latch, 3))
					{
						// The low nibble is the ADC0838 multiplexer word: SGL/DIF, ODD/SIGN,
						// SELECT1, SELECT0. In differential mode, ODD/SIGN = 0 converts
						// CH(2n) - CH(2n+1) and ODD/SIGN = 1 converts CH(2n+1) - CH(2n); a
						// negative difference reads as 0. The games read both polarities and
						// rebuild the position as 0x100 + first - second.
						// ANn holds CH(2n+1) - CH(2n) as a 9-bit signed value.
						const s32 diff = util::sext(m_analog_input[m_i2c.addr_latch & 0x3]->read(), 9);
						res = std::clamp<s32>(BIT(m_i2c.addr_latch, 2) ? diff : -diff, 0, 0xff);
					}
					else
					{
						const u16 adc_value = m_analog_input[m_i2c.addr_latch & 0x3]->read();
						// FIXME: single-ended mode, only the supply voltage above is known
						const u8 adc_nibble = BIT(m_i2c.addr_latch, 2) ? 0 : 8;

						res = (adc_value) >> adc_nibble;
					}
				}
				else
					LOG("I2C: unmapped read access %02x\n", m_i2c.addr_latch);
			}
			else
				LOG("I2C: read access %02x in write mode!\n", m_i2c.addr_latch);

			// generate interrupt if interrupt are enabled
			/*if (m_i2c.cr & 0x40)
			{
			    printf("I2C interrupt\n");
			    mpc8240_interrupt(MPC8240_I2C_IRQ);

			    // set interrupt flag in status register
			    m_i2c.sr |= 0x2;
			}*/
		}
	}

	return res;
}

template <typename Base>
void viper_board<Base>::i2cdr_w(offs_t offset, uint8_t data)
{
	if (m_i2c.cr & 0x80)     // only do anything if the I2C module is enabled
	{
		if (m_i2c.state == I2C_STATE_ADDRESS_CYCLE)          // waiting for address cycle
		{
			//int rw = data & 1;
			m_i2c.rw = bool(data & 1);
			m_i2c.addr_latch = (data >> 1) & 0x7f;
			LOGI2C("I2C address cycle %s, addr = %02X \n"
				, m_i2c.rw ? "read" : "write"
				, m_i2c.addr_latch
			);
			m_i2c.state = I2C_STATE_DATA_TRANSFER;

			m_i2c.timer->adjust(attotime::from_hz(I2C_TIMER_FREQ));
		}
		else if (m_i2c.state == I2C_STATE_DATA_TRANSFER)     // waiting for data transfer
		{
			LOGI2C("I2C data transfer, data = %02x\n", data);
			m_i2c.state = I2C_STATE_ADDRESS_CYCLE;

			m_i2c.timer->adjust(attotime::from_hz(I2C_TIMER_FREQ));
		}
	}
}

template <typename Base>
TIMER_CALLBACK_MEMBER(viper_board<Base>::i2c_timer_callback)
{
	// set transfer complete in status register
	m_i2c.sr |= 0x80;

	// generate interrupt if interrupt are enabled
	if (m_i2c.cr & 0x40)
	{
		LOGI2C("I2C interrupt\n");
		mpc8240_interrupt(MPC8240_I2C_IRQ);

		// set interrupt flag in status register
		m_i2c.sr |= 0x2;
	}
}

// NOTE: swapendian_int*/8-bit ports used as a temp measure
// handling with endianness can be done thru new PCI model later on (the EPIC is natively LE)

// NOTE: not everything is "EPIC" but rather is space from the SoC that includes the EPIC.
// Also a subset of I2O/DMAC/ATU/data path diags are mappable thru a 0x1000 window PCSRBAR,
// while this full range thru EUMBBAR.
template <typename Base>
void viper_board<Base>::mpc8240_soc_map(address_map &map)
{
//  map(0x00000, 0x00fff) I2O
//  map(0x01000, 0x01fff) DMAC
//  map(0x02000, 0x02fff) ATU Address Translation Unit
	// I2C
	map(0x03000, 0x03000).lrw8(
		NAME([this] (offs_t offset) {
			return m_i2c.adr;
		}),
		NAME([this] (offs_t offset, u8 data) {
			LOGI2C("I2CADR %02x\n", data);
			m_i2c.adr = data;
		})
	);
	map(0x03004, 0x03004).lrw8(
		NAME([this] (offs_t offset) {
			return m_i2c.fdr;
		}),
		NAME([this] (offs_t offset, u8 data) {
			m_i2c.fdr = data & 0x3f;
			LOGI2C("I2CFDR FDR %02x\n", m_i2c.fdr);
		})
	);
	map(0x03005, 0x03005).lrw8(
		NAME([this] (offs_t offset) {
			return m_i2c.dffsr;
		}),
		NAME([this] (offs_t offset, u8 data) {
			m_i2c.dffsr = data & 0x3f;
			LOGI2C("I2CFDR DFFSR %02x\n", m_i2c.dffsr);
		})
	);
	map(0x03008, 0x03008).lrw8(
		NAME([this] (offs_t offset) {
			return m_i2c.cr;
		}),
		NAME([this] (offs_t offset, u8 data) {
			if ((m_i2c.cr & 0x80) == 0 && (data & 0x80) != 0)
			{
				m_i2c.state = I2C_STATE_ADDRESS_CYCLE;
			}
			if ((m_i2c.cr & 0x10) != (data & 0x10))
			{
				m_i2c.state = I2C_STATE_ADDRESS_CYCLE;
			}
			m_i2c.cr = data;
			LOGI2C("I2CCR %02x\n", data);
		})
	);
	map(0x0300c, 0x0300c).lrw8(
		NAME([this] (offs_t offset) {
			return m_i2c.sr;
		}),
		NAME([this] (offs_t offset, u8 data) {
			// TODO: very wrong, only bits 4 & 2 writeable
			m_i2c.sr = data;
			LOGI2C("I2CSR %02x\n", data);
		})
	);
	map(0x03010, 0x03010).rw(FUNC(viper_board::i2cdr_r), FUNC(viper_board::i2cdr_w));
//  map(0x04000, 0x3ffff) <reserved>

//  map(0x40000, 0x7ffff) EPIC
	map(0x41030, 0x41033).lw32(
		NAME([this] (offs_t offset, u32 data, u32 mem_mask) {
			data = swapendian_int32(data);
			m_epic.eicr = data;
			LOG("EICR %08x\n", data);
			if (BIT(data, 27))
				throw emu_fatalerror("EPIC: serial interrupts mode not implemented\n");
		})
	);
	map(0x41080, 0x41083).lr32(
		NAME([this] (offs_t offset) {
			if (!machine().side_effects_disabled())
				LOG("EVI read\n");
			// step = 1, device_id = 0, vendor_id = 0
			return swapendian_int32(0x00010000);
		})
	);
	map(0x410e0, 0x410e0).lw8(
		NAME([this] (offs_t offset, u8 data) {
			m_epic.svr = data;
			LOGIRQ("SVR %02x\n", data);
		})
	);

	map(0x41110, 0x41113).select(0xc0).lw32(
		NAME([this] (offs_t offset, u32 data, u32 mem_mask) {
			int timer_num = offset >> 4;
			data = swapendian_int32(data);

			m_epic.global_timer[timer_num].enable = (data & 0x80000000) ? 0 : 1;
			m_epic.global_timer[timer_num].base_count = data & 0x7fffffff;

			if (m_epic.global_timer[timer_num].enable && m_epic.global_timer[timer_num].base_count > 0)
			{
				attotime timer_duration = attotime::from_hz(TIMER_CLOCK / m_epic.global_timer[timer_num].base_count);
				m_epic.global_timer[timer_num].timer->adjust(timer_duration, timer_num);

				LOGTIMER("EPIC GTIMER%d: next in %s\n", timer_num, (timer_duration / 8).as_string() );
			}
			else
			{
				m_epic.global_timer[timer_num].timer->reset();
			}
		})
	);

	map(0x41120, 0x41123).select(0xc0).lrw32(
		NAME([this] (offs_t offset) {
			u32 ret = 0;
			int timer_num = offset >> 4;

			ret |= m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].mask ? 0x80000000 : 0;
			ret |= m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].priority << 16;
			ret |= m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].vector;
			ret |= m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].active ? 0x40000000 : 0;
			return swapendian_int32(ret);
		}),
		NAME([this] (offs_t offset, u32 data, u32 mem_mask) {
			int timer_num = offset >> 4;

			data = swapendian_int32(data);

			m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].mask = (data & 0x80000000) ? 1 : 0;
			m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].priority = (data >> 16) & 0xf;
			m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].vector = data & 0xff;

			LOGIRQ("GTVPR%d %08x\n", timer_num, data);

			if (!machine().side_effects_disabled())
				epic_update_interrupts();
		})
	);
	map(0x41130, 0x41130).select(0xc0).lw8(
		NAME([this] (offs_t offset, u8 data) {
			int timer_num = offset >> 4;

			m_epic.irq[MPC8240_GTIMER0_IRQ + timer_num].destination = data & 0x1;

			if (data)
				throw emu_fatalerror("GTDR%d in P1 mode", timer_num, data & 1);
		})
	);

	map(0x50200, 0x50203).select(0x1e0).lrw32(
		NAME([this] (offs_t offset) {
			u32 ret = 0;
			int irq = offset >> 3;

			ret |= m_epic.irq[MPC8240_IRQ0 + irq].mask ? 0x80000000 : 0;
			ret |= m_epic.irq[MPC8240_IRQ0 + irq].priority << 16;
			ret |= m_epic.irq[MPC8240_IRQ0 + irq].vector;
			ret |= m_epic.irq[MPC8240_IRQ0 + irq].active ? 0x40000000 : 0;
			return swapendian_int32(ret);
		}),
		NAME([this] (offs_t offset, u32 data, u32 mem_mask) {
			int irq = offset >> 3;

			data = swapendian_int32(data);
			m_epic.irq[MPC8240_IRQ0 + irq].mask = (data & 0x80000000) ? 1 : 0;
			m_epic.irq[MPC8240_IRQ0 + irq].priority = (data >> 16) & 0xf;
			m_epic.irq[MPC8240_IRQ0 + irq].vector = data & 0xff;

			LOGIRQ("IVPR%d %08x\n", irq, data);

			if (!machine().side_effects_disabled())
				epic_update_interrupts();
		})
	);
	map(0x50210, 0x50210).select(0x1e0).lw8(
		NAME([this] (offs_t offset, u8 data) {
			int irq = offset >> 3;

			m_epic.irq[MPC8240_IRQ0 + irq].destination = data & 0x1;

			if (data)
				throw emu_fatalerror("IDR%d in P1 mode", irq, data & 1);
		})
	);
	map(0x51020, 0x51023).lrw32(
		NAME([this] (offs_t offset) {
			u32 ret = 0;

			ret |= m_epic.irq[MPC8240_I2C_IRQ].mask ? 0x80000000 : 0;
			ret |= m_epic.irq[MPC8240_I2C_IRQ].priority << 16;
			ret |= m_epic.irq[MPC8240_I2C_IRQ].vector;
			ret |= m_epic.irq[MPC8240_I2C_IRQ].active ? 0x40000000 : 0;
			return swapendian_int32(ret);
		}),
		NAME([this] (offs_t offset, u32 data, u32 mem_mask) {
			data = swapendian_int32(data);

			m_epic.irq[MPC8240_I2C_IRQ].mask = (data & 0x80000000) ? 1 : 0;
			m_epic.irq[MPC8240_I2C_IRQ].priority = (data >> 16) & 0xf;
			m_epic.irq[MPC8240_I2C_IRQ].vector = data & 0xff;

			LOGIRQ("IIVPR0 %08x\n", data);

			if (!machine().side_effects_disabled())
				epic_update_interrupts();
		})
	);
	map(0x51030, 0x51030).lw8(
		NAME([this] (offs_t, u8 data) {
			m_epic.irq[MPC8240_I2C_IRQ].destination = data & 0x1;
			if (data)
				throw emu_fatalerror("I2C IRQ in P1 mode");
			// epic_update_interrupts();
		})
	);
	map(0x60080, 0x60080).lw8(
		NAME([this] (offs_t offset, u8 data) {
			m_epic.pctpr = data & 0xf;
			epic_update_interrupts();
		})
	);
	// IACK
	map(0x600a0, 0x600a0).lr8(
		NAME([this] (offs_t offset) {
			u8 ret = 0;
			if (!machine().side_effects_disabled())
				epic_update_interrupts();
			// spurious vector register is returned if no pending interrupts
			ret = (m_epic.active_irq >= 0) ? m_epic.iack : m_epic.svr;
			return ret;
		})
	);
	// w/o strobe
	map(0x600b0, 0x600b0).lw8(
		NAME([this] (offs_t offset, u8 data) {
			// spammy
			//LOGIRQ("EOI IRQ%d ACK\n", m_epic.active_irq);

			m_epic.irq[m_epic.active_irq].active = 0;
			m_epic.active_irq = -1;

			epic_update_interrupts();
		})
	);
//  map(0x80000, 0xfefff) <reserved>
//  map(0xff000, 0xff017) data path diags
//  map(0xff018, 0xff048) data path diags watchpoints
//  map(0xff04d, 0xfffff) <reserved>
}

template <typename Base>
TIMER_CALLBACK_MEMBER(viper_board<Base>::epic_global_timer_callback)
{
	int timer_num = param;

	if (m_epic.global_timer[timer_num].enable && m_epic.global_timer[timer_num].base_count > 0)
	{
		attotime timer_duration = attotime::from_hz(TIMER_CLOCK / m_epic.global_timer[timer_num].base_count);
		m_epic.global_timer[timer_num].timer->adjust(timer_duration, timer_num);

		LOGTIMER("EPIC GTIMER%d: next in %s\n", timer_num, timer_duration.as_string() );
	}
	else
	{
		m_epic.global_timer[timer_num].timer->reset();
	}

	mpc8240_interrupt(MPC8240_GTIMER0_IRQ + timer_num);
}


template <typename Base>
void viper_board<Base>::epic_update_interrupts()
{
	int irq = -1;
	int priority = -1;

	// Do not change the state until current irq is fully serviced.
	if (m_epic.active_irq >= 0)
		return;

	// find the highest priority pending interrupt
	for (int i = MPC8240_NUM_INTERRUPTS - 1; i >= 0; i--)
	{
		if (m_epic.irq[i].pending)
		{
			// pending interrupt can only be serviced if its mask is enabled
			// and priority is above PCTPR (> 1 for Konami Viper)
			if (m_epic.irq[i].mask == 0 && m_epic.irq[i].priority > m_epic.pctpr)
			{
				if (m_epic.irq[i].priority > priority)
				{
					irq = i;
					priority = m_epic.irq[i].priority;
				}
			}
		}
	}

	if (irq >= 0 && m_epic.active_irq == -1)
	{
		m_epic.active_irq = irq;
		m_epic.irq[m_epic.active_irq].pending = 0;
		m_epic.irq[m_epic.active_irq].active = 1;

		m_epic.iack = m_epic.irq[m_epic.active_irq].vector;

		//if (irq > 4 && irq < 20)
			LOGIRQ("EPIC IRQ%d taken vector = %02X\n", irq, m_epic.iack);

		m_maincpu->set_input_line(INPUT_LINE_IRQ0, ASSERT_LINE);
	}
	else
	{
		m_maincpu->set_input_line(INPUT_LINE_IRQ0, CLEAR_LINE);
	}
}

template <typename Base>
void viper_board<Base>::mpc8240_interrupt(int irq)
{
	m_epic.irq[irq].pending = 1;
	epic_update_interrupts();
}

template <typename Base>
void viper_board<Base>::mpc8240_epic_init()
{
	m_epic = MPC8240_EPIC();
	m_epic.global_timer[0].timer = timer_alloc(FUNC(viper_board::epic_global_timer_callback), this);
	m_epic.global_timer[1].timer = timer_alloc(FUNC(viper_board::epic_global_timer_callback), this);
	m_epic.global_timer[2].timer = timer_alloc(FUNC(viper_board::epic_global_timer_callback), this);
	m_epic.global_timer[3].timer = timer_alloc(FUNC(viper_board::epic_global_timer_callback), this);
}

template <typename Base>
void viper_board<Base>::mpc8240_epic_reset()
{
	for (int i = 0; i < MPC8240_NUM_INTERRUPTS; i++)
	{
		m_epic.irq[i].mask = 1;
	}

	for (auto &gt : m_epic.global_timer)
	{
		gt.enable = 0;
		gt.timer->reset();
	}

	m_epic.active_irq = -1;
	m_epic.pctpr = 0xf;
}

/*****************************************************************************/


static const uint8_t cf_card_tuples[] =
{
	0x01,       // Device Tuple
	0x01,       // Tuple size
	0xd0,       // Device Type Func Spec

	0x1a,       // Config Tuple
	0xff,       // Tuple size (last?)
	0x03,       // CCR base size
	0x00,       // last config index?
	0x00, 0x01, 0x00, 0x00,     // CCR base (0x00000100)
};

template <typename Base>
uint64_t viper_board<Base>::cf_card_data_r(offs_t offset, uint64_t mem_mask)
{
	uint64_t r = 0;

	if (ACCESSING_BITS_16_31)
	{
		switch (offset & 0xf)
		{
			case 0x8:   // Duplicate Even RD Data
				r |= m_ata->cs0_r(0) << 16;
				break;

			default:
				throw emu_fatalerror("%s:cf_card_data_r: IDE reg %02X\n", machine().describe_context().c_str(), offset & 0xf);
		}
	}
	return r;
}

template <typename Base>
void viper_board<Base>::cf_card_data_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	if (ACCESSING_BITS_16_31)
	{
		switch (offset & 0xf)
		{
			case 0x8:   // Duplicate Even RD Data
				m_ata->cs0_w(0, data >> 16);
				break;

			default:
				throw emu_fatalerror("%s:cf_card_data_w: IDE reg %02X, %04X\n", machine().describe_context().c_str(), offset & 0xf, (uint16_t)(data >> 16));
		}
	}
}

template <typename Base>
uint64_t viper_board<Base>::cf_card_r(offs_t offset, uint64_t mem_mask)
{
	uint64_t r = 0;

	if (ACCESSING_BITS_16_31)
	{
		if (m_cf_card_ide)
		{
			switch (offset & 0xf)
			{
				case 0x0:   // Even RD Data
				case 0x1:   // Error
				case 0x2:   // Sector Count
				case 0x3:   // Sector No.
				case 0x4:   // Cylinder Low
				case 0x5:   // Cylinder High
				case 0x6:   // Select Card/Head
				case 0x7:   // Status
					r |= m_ata->cs0_r(offset & 7) << 16;
					break;

				//case 0x8: // Duplicate Even RD Data
				//case 0x9: // Duplicate Odd RD Data

				case 0xd:   // Duplicate Error
					r |= m_ata->cs0_r(1) << 16;
					break;
				case 0xe:   // Alt Status
				case 0xf:   // Drive Address
					r |= m_ata->cs1_r(offset & 7) << 16;
					break;

				default:
					util::stream_format(std::cerr, "%s:compact_flash_r: IDE reg %02X\n", machine().describe_context(), offset & 0xf);
			}
		}
		else
		{
			int reg = offset;

			logerror("cf_r: %04X\n", reg);

			if ((reg >> 1) < sizeof(cf_card_tuples))
			{
				r |= cf_card_tuples[reg >> 1] << 16;
			}
			else
			{
				throw emu_fatalerror("%s:compact_flash_r: reg %02X\n", machine().describe_context().c_str(), reg);
			}
		}
	}
	return r;
}

template <typename Base>
void viper_board<Base>::cf_card_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	//logerror("%s:compact_flash_w: %08X%08X, %08X, %08X%08X\n", machine().describe_context(), (uint32_t)(data>>32), (uint32_t)(data), offset, (uint32_t)(mem_mask >> 32), (uint32_t)(mem_mask));

	if (ACCESSING_BITS_16_31)
	{
		if (offset < 0x10)
		{
			switch (offset & 0xf)
			{
				case 0x0:   // Even WR Data
				case 0x1:   // Features
				case 0x2:   // Sector Count
				case 0x3:   // Sector No.
				case 0x4:   // Cylinder Low
				case 0x5:   // Cylinder High
				case 0x6:   // Select Card/Head
				case 0x7:   // Command
					m_ata->cs0_w(offset & 7, data >> 16);
					break;

				//case 0x8: // Duplicate Even WR Data
				//case 0x9: // Duplicate Odd WR Data

				case 0xd:   // Duplicate Features
					m_ata->cs0_w(1, data >> 16);
					break;
				case 0xe:   // Device Ctl
				case 0xf:   // Reserved
					m_ata->cs1_w(offset & 7, data >> 16);
					break;

				default:
					throw emu_fatalerror("%s:compact_flash_w: IDE reg %02X, data %04X\n", machine().describe_context().c_str(), offset & 0xf, (uint16_t)((data >> 16) & 0xffff));
			}
		}
		else if (offset >= 0x100)
		{
			switch (offset)
			{
				case 0x100:
					if ((data >> 16) & 0x80)
					{
						m_cf_card_ide = 1;

						m_ata->reset();
					}
					break;

				default:
					throw emu_fatalerror("%s:compact_flash_w: reg %02X, data %04X\n", machine().describe_context().c_str(), offset, (uint16_t)((data >> 16) & 0xffff));
			}
		}
	}
}

template <typename Base>
void viper_board<Base>::unk2_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	if (ACCESSING_BITS_56_63)
	{
		m_cf_card_ide = 0;
	}
}




template <typename Base>
uint64_t viper_board<Base>::ata_r(offs_t offset, uint64_t mem_mask)
{
	uint64_t r = 0;

	if (ACCESSING_BITS_16_31)
	{
		int reg = (offset >> 4) & 0x7;

		switch(offset & 0x80)
		{
		case 0x00:
			r |= m_ata->cs0_r(reg) << 16;
			break;
		case 0x80:
			r |= m_ata->cs1_r(reg) << 16;
			break;
		}
	}

	return r;
}

template <typename Base>
void viper_board<Base>::ata_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	if (ACCESSING_BITS_16_31)
	{
		int reg = (offset >> 4) & 0x7;

		switch(offset & 0x80)
		{
		case 0x00:
			m_ata->cs0_w(reg, data >> 16);
			break;
		case 0x80:
			m_ata->cs1_w(reg, data >> 16);
			break;
		}
	}
}

template <typename Base>
uint64_t viper_board<Base>::voodoo3_io_r(offs_t offset, uint64_t mem_mask)
{
	return read64be_with_32sle_device_handler(read32s_delegate(*m_voodoo, FUNC(voodoo_3_device::read_io)), offset, mem_mask);
}
template <typename Base>
void viper_board<Base>::voodoo3_io_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
//  printf("voodoo3_io_w: %08X%08X, %08X at %08X\n", (uint32_t)(data >> 32), (uint32_t)(data), offset, m_maincpu->pc());

	write64be_with_32sle_device_handler(write32s_delegate(*m_voodoo, FUNC(voodoo_3_device::write_io)), offset, data, mem_mask);
}

template <typename Base>
uint64_t viper_board<Base>::voodoo3_r(offs_t offset, uint64_t mem_mask)
{
	return read64be_with_32sle_device_handler(read32s_delegate(*m_voodoo, FUNC(voodoo_3_device::read)), offset, mem_mask);
}
template <typename Base>
void viper_board<Base>::voodoo3_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
//  printf("voodoo3_w: %08X%08X, %08X at %08X\n", (uint32_t)(data >> 32), (uint32_t)(data), offset, m_maincpu->pc());

	write64be_with_32sle_device_handler(write32s_delegate(*m_voodoo, FUNC(voodoo_3_device::write)), offset, data, mem_mask);
}

template <typename Base>
uint64_t viper_board<Base>::voodoo3_lfb_r(offs_t offset, uint64_t mem_mask)
{
	return read64be_with_32sle_device_handler(read32s_delegate(*m_voodoo, FUNC(voodoo_3_device::read_lfb)), offset, mem_mask);
}
template <typename Base>
void viper_board<Base>::voodoo3_lfb_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
//  printf("voodoo3_lfb_w: %08X%08X, %08X at %08X\n", (uint32_t)(data >> 32), (uint32_t)(data), offset, m_maincpu->pc());

	write64be_with_32sle_device_handler(write32s_delegate(*m_voodoo, FUNC(voodoo_3_device::write_lfb)), offset, data, mem_mask);
}


template <typename Base>
uint8_t viper_board<Base>::input_r(offs_t offset)
{
#if 0
	uint64_t r = 0;
	//return 0;//0x0000400000000000U;

	r |= 0xffff00000000ffffU;

	if (ACCESSING_BITS_40_47)
	{
		uint64_t reg = 0;
		reg |= (m_ds2430->data_r() << 5);
		reg |= 0x40;        // if this bit is 0, loads a disk copier instead
		//r |= 0x04;    // screen flip
		reg |= 0x08;      // memory card check (1 = enable)

		r |= reg << 40;

		//r |= (uint64_t)(m_ds2430->data_r() << 5) << 40;
		//r |= 0x0000400000000000U;

		//r |= 0x0000040000000000U; // screen flip
		//r |= 0x0000080000000000U; // memory card check (1 = enable)
	}
	if (ACCESSING_BITS_32_39)
	{
		uint64_t reg = ioport("IN0")->read();
		r |= reg << 32;
	}
	if (ACCESSING_BITS_24_31)
	{
		uint64_t reg = ioport("IN1")->read();
		r |= reg << 24;
	}
	if (ACCESSING_BITS_16_23)
	{
		uint64_t reg = 0;
		//reg |= 0x80;                  // memory card check for boxingm
		//reg |= 0x40;                  // memory card check for tsurugi
		reg |= 0x3f;

		r |= reg << 16;
	}

	return r;
#else
	return (m_io_ports[offset & 7])->read();
#endif
}

template <typename Base>
void viper_board<Base>::output_w(offs_t offset, uint8_t data)
{
	/*
	 * -11- ---- always enabled, bit 6 first then bit 5 (sound engine control?)
	 * ---1 ---- enabled in tsurugi/mocapglf
	 * ---- x--- output 1
	 *           \- start button lamp for sscopex
	 *           \- rotating light for mocapb
	 * ---- -x-- output 0
	 *           \- start button lamp for mocapglf
	 *           \- coin lockout for mfightc
	 *           \- scope enable for sscopex
	 *           \- start button lamp for mocapb
	 * ---- --xx coin counters
	 *           \- sscopefh sends signals depending on the coin type
	 */
	if (offset == 0)
	{
		machine().bookkeeping().coin_counter_w(0, BIT(data, 0));
		machine().bookkeeping().coin_counter_w(1, BIT(data, 1));
		m_sound_irq_enabled = bool(BIT(data, 5));
		return;
	}
	LOG("output_w %02x -> %02x\n", offset, data);
}

template <typename Base>
uint8_t viper_board<Base>::ds2430_r()
{
	if (!machine().side_effects_disabled())
		m_ds2430->data_w(0);

	return 0;
}

template <typename Base>
void viper_board<Base>::ds2430_w(uint8_t data)
{
	m_ds2430->data_w(1);
}

template <typename Base>
uint8_t viper_board<Base>::ds2430_ext_r()
{
	if (m_ds2430_ext.found() && !machine().side_effects_disabled())
		m_ds2430_ext->data_w(0);

	return 0;
}

template <typename Base>
void viper_board<Base>::ds2430_ext_w(uint8_t data)
{
	if (m_ds2430_ext.found())
		m_ds2430_ext->data_w(1);
}

template <typename Base>
void viper_board<Base>::unk1a_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	if (ACCESSING_BITS_56_63)
	{
	//  printf("%s unk1a_w: %08X%08X, %08X (mask %08X%08X) at %08X\n", machine().describe_context().c_str(), (uint32_t)(data >> 32), (uint32_t)data, offset, (uint32_t)(mem_mask >> 32), (uint32_t)mem_mask);
	}
}

template <typename Base>
void viper_board<Base>::unk1b_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	if (ACCESSING_BITS_56_63)
	{
		// HACK: put DS2430A in reset state (probably side effect of enabling initial output on a GPIO pin)
		m_ds2430->data_w(0);
		if (m_ds2430_ext.found())
			m_ds2430_ext->data_w(0);
	//  printf("%s unk1b_w: %08X%08X, %08X (mask %08X%08X) at %08X\n", machine().describe_context().c_str(), (uint32_t)(data >> 32), (uint32_t)data, offset, (uint32_t)(mem_mask >> 32), (uint32_t)mem_mask);
	}
}

template <typename Base>
uint64_t viper_board<Base>::unk_serial_r(offs_t offset, uint64_t mem_mask)
{
	uint64_t r = 0;
	if (ACCESSING_BITS_16_31)
	{
		int bit = m_unk_serial_data_r & 0x1;
		m_unk_serial_data_r >>= 1;
		r |= bit << 17;
	}
	return r;
}

template <typename Base>
void viper_board<Base>::unk_serial_w(offs_t offset, uint64_t data, uint64_t mem_mask)
{
	if (ACCESSING_BITS_16_31)
	{
		if (data & 0x10000)
		{
			int bit = (data & 0x20000) ? 1 : 0;
			if (m_unk_serial_bit_w < 8)
			{
				if (m_unk_serial_bit_w > 0)
					m_unk_serial_cmd <<= 1;
				m_unk_serial_cmd |= bit;
			}
			else
			{
				if (m_unk_serial_bit_w > 8)
					m_unk_serial_data <<= 1;
				m_unk_serial_data |= bit;
			}
			m_unk_serial_bit_w++;

			if (m_unk_serial_bit_w == 8)
			{
				if ((m_unk_serial_cmd & 0x80) == 0)     // register read
				{
					int reg = m_unk_serial_cmd & 0x7f;
					uint8_t data = m_unk_serial_regs[reg];

					m_unk_serial_data_r = ((data & 0x1) << 7) | ((data & 0x2) << 5) | ((data & 0x4) << 3) | ((data & 0x8) << 1) | ((data & 0x10) >> 1) | ((data & 0x20) >> 3) | ((data & 0x40) >> 5) | ((data & 0x80) >> 7);

					logerror("unk_serial read reg %02X: %04X\n", reg, data);
				}
			}
			if (m_unk_serial_bit_w == 16)
			{
				if (m_unk_serial_cmd & 0x80)                // register write
				{
					int reg = m_unk_serial_cmd & 0x7f;
					m_unk_serial_regs[reg] = m_unk_serial_data;
					logerror("unk_serial write reg %02X: %04X\n", reg, m_unk_serial_data);
				}

				m_unk_serial_bit_w = 0;
				m_unk_serial_cmd = 0;
				m_unk_serial_data = 0;
			}
		}
	}
}

/*****************************************************************************/

template <typename Base>
void viper_board<Base>::viper_map(address_map &map)
{
//  map.unmap_value_high();
	map(0x00000000, 0x00ffffff).mirror(0x1000000).ram().share("workram");
	map(0x80000000, 0x800fffff).m(*this, FUNC(viper_board::mpc8240_soc_map));
	map(0x82000000, 0x83ffffff).rw(FUNC(viper_board::voodoo3_r), FUNC(viper_board::voodoo3_w));
	map(0x84000000, 0x85ffffff).rw(FUNC(viper_board::voodoo3_lfb_r), FUNC(viper_board::voodoo3_lfb_w));
	// I/O space, Voodoo 3 sets 0x00800001 as BAR2
	map(0xfe800000, 0xfe8000ff).rw(FUNC(viper_board::voodoo3_io_r), FUNC(viper_board::voodoo3_io_w));
	map(0xfec00000, 0xfedfffff).rw(m_pcihost, FUNC(viper_host_device::cfg_addr_r), FUNC(viper_host_device::cfg_addr_w));
	map(0xfee00000, 0xfeefffff).rw(m_pcihost, FUNC(viper_host_device::cfg_data_r), FUNC(viper_host_device::cfg_data_w));
	// 0xff000000, 0xff000fff - cf_card_data_r/w (installed in DRIVER_INIT(vipercf))
	// 0xff200000, 0xff200fff - cf_card_r/w (installed in DRIVER_INIT(vipercf))
	// 0xff300000, 0xff300fff - ata_r/w (installed in DRIVER_INIT(viperhd))
//  map(0xff400xxx, 0xff400xxx) ppp2nd sense device
	map(0xffe00000, 0xffe0000f).rw(m_duart_com, FUNC(pc16552_device::read), FUNC(pc16552_device::write));
	map(0xffe08000, 0xffe08007).nopw(); // timestamp? watchdog?
	map(0xffe10000, 0xffe10007).rw(FUNC(viper_board::input_r), FUNC(viper_board::output_w));
	map(0xffe20000, 0xffe20007).nopw(); // motor k-type for deluxe force feedback (xtrial, gticlub2, jpark3)
	map(0xffe28000, 0xffe28007).nopw(); // ppp2nd/boxingm extended leds
	map(0xffe28000, 0xffe28007).nopr(); // sscopex busy flag for secondary screen?
	// boxingm reads and writes here to read the pad sensor values, 2nd adc?
	// $10 bit 7 (w) clk_write, $18 bit 7 (r) do_read
//  map(0xffe28008, 0xffe2801f).noprw();
	map(0xffe30000, 0xffe31fff).rw("m48t58", FUNC(timekeeper_device::read), FUNC(timekeeper_device::write));
	map(0xffe40000, 0xffe40007).noprw(); // JTAG? 0x00 on normal operation, other values on POST,
	map(0xffe50000, 0xffe50007).w(FUNC(viper_board::unk2_w));
	map(0xffe60000, 0xffe60007).noprw();
	map(0xffe70000, 0xffe70000).rw(FUNC(viper_board::ds2430_r), FUNC(viper_board::ds2430_w));
	map(0xffe78000, 0xffe78000).rw(FUNC(viper_board::ds2430_ext_r), FUNC(viper_board::ds2430_ext_w));
	map(0xffe80000, 0xffe80007).w(FUNC(viper_board::unk1a_w));
	map(0xffe88000, 0xffe88007).w(FUNC(viper_board::unk1b_w));
	map(0xffe98000, 0xffe98007).m(m_lanc, FUNC(k056230_viper_device::regs_map));
	map(0xffe9a000, 0xffe9bfff).rw(m_lanc, FUNC(k056230_viper_device::ram_r), FUNC(k056230_viper_device::ram_w));
	map(0xffea0000, 0xffea0007).lr8(
		NAME([this] (offs_t offset) {
			const u8 res = m_gun_input[offset >> 1]->read() >> ((offset & 1) ? 0 : 8);
			return res;
		})
	).nopw(); // Gun sensor? Read heavily by p9112
	map(0xffea8000, 0xffea8007).nopw(); // sound DMA trigger for block request?
	map(0xfff00000, 0xfff3ffff).rom().region("user1", 0);       // Boot ROM
}

template <typename Base>
void viper_board<Base>::wcombat_map(address_map &map)
{
	viper_serial_boards_map(map);
	// TODO: board on the left board of a Japanese or Asian linked cabinet: four
	// channels of 8-bit status/32-bit counters (polled at 0xff600500 + 0xc0 * n)
	// and 16 KB of RAM, a byte every 8 bytes; the game only tests the RAM at boot
	map(0xff600000, 0xff61ffff).noprw();
	map(0xff620000, 0xff63ffff).ram();
}

template <typename Base>
void viper_board<Base>::viper_serial_boards_map(address_map &map)
{
	viper_map(map);
	map(0xffe00000, 0xffe0000f).w(FUNC(viper_board::serial_boards_duart_w));
}

template <typename Base>
void viper_board<Base>::serial_boards_duart_w(offs_t offset, u8 data)
{
	// the divisor (DLAB set) and line control of each UART, for its board
	int const chan = BIT(offset, 3);
	u8 const reg = offset & 7;
	u8 &lcr = m_com_lcr[chan];
	u16 &divisor = m_com_divisor[chan];
	if (BIT(lcr, 7) && (reg == 0))
		divisor = (divisor & 0xff00) | data;
	else if (BIT(lcr, 7) && (reg == 1))
		divisor = (divisor & 0x00ff) | (data << 8);
	else if (reg == 3)
		lcr = data;
	if ((reg == 3) || (BIT(lcr, 7) && (reg <= 1)))
	{
		if ((chan == 0) && m_p911_sensor)
			m_p911_sensor->set_line(divisor, lcr);
		if ((chan == 1) && m_p911_body)
			m_p911_body->set_line(divisor, lcr);
		if ((chan == 1) && m_wcombat_gun)
			m_wcombat_gun->set_line(divisor, lcr);
		if ((chan == 1) && m_wcombat_io)
			m_wcombat_io->set_line(divisor, lcr);
		if ((chan == 1) && m_mfightc_center)
			m_mfightc_center->set_line(divisor, lcr);
	}
	m_duart_com->write(offset, data);
}

template <typename Base>
void viper_board<Base>::viper_ppp_map(address_map &map)
{
	viper_map(map);
	map(0xff400108, 0xff40012f).nopw(); // ppp2nd lamps
	map(0xff400200, 0xff40023f).r(FUNC(viper_board::ppp_sensor_r));
}

/*****************************************************************************/

template <typename Base>
int viper_board<Base>::ds2430_combined_r()
{
	// Inactive DS2430A is held in reset state
	return m_ds2430->data_r() || m_ds2430_ext->data_r();
}

static INPUT_PORTS_START( viper )
	PORT_START("IN0")
	PORT_BIT( 0xff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("IN1")
	PORT_BIT( 0xff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("IN2")
	PORT_DIPNAME( 0x01, 0x01, "DIP4" ) PORT_DIPLOCATION("SW:4")
	PORT_DIPSETTING( 0x01, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x02, 0x02, "DIP3" ) PORT_DIPLOCATION("SW:3")
	PORT_DIPSETTING( 0x02, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x04, 0x04, "DIP2" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x04, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x08, 0x08, "DIP1" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_BIT( 0x10, IP_ACTIVE_HIGH, IPT_UNKNOWN )
	PORT_BIT( 0x20, IP_ACTIVE_HIGH, IPT_CUSTOM ) PORT_READ_LINE_DEVICE_MEMBER("ds2430", FUNC(ds2430a_device::data_r))
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_UNKNOWN ) // if this bit is 0, loads a disk copier instead
	PORT_BIT( 0x80, IP_ACTIVE_HIGH, IPT_UNKNOWN )

	PORT_START("IN3")
	PORT_BIT( 0x01, IP_ACTIVE_LOW, IPT_SERVICE1 )
	PORT_SERVICE_NO_TOGGLE( 0x02, IP_ACTIVE_LOW )
	PORT_BIT( 0x04, IP_ACTIVE_LOW, IPT_COIN1 )
	PORT_BIT( 0x08, IP_ACTIVE_LOW, IPT_COIN2 )
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_START1 )
	PORT_DIPNAME( 0x20, 0x20, "3-5" )
	PORT_DIPSETTING(    0x20, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x40, 0x40, "3-6" )
	PORT_DIPSETTING(    0x40, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x80, 0x80, "3-7" )
	PORT_DIPSETTING(    0x80, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )

	PORT_START("IN4")
	PORT_DIPNAME( 0x01, 0x01, "4-0" )
	PORT_DIPSETTING(    0x01, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x02, 0x02, "4-1" )
	PORT_DIPSETTING(    0x02, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x04, 0x04, "4-2" )
	PORT_DIPSETTING(    0x04, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x08, 0x08, "4-3" )
	PORT_DIPSETTING(    0x08, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	// following bits controls screen mux in Mocap Golf?
	PORT_DIPNAME( 0x10, 0x10, "4-4" )
	PORT_DIPSETTING(    0x10, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x20, 0x20, "4-5" )
	PORT_DIPSETTING(    0x20, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x40, 0x40, "4-6" )
	PORT_DIPSETTING(    0x40, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x80, 0x80, "4-7" )
	PORT_DIPSETTING(    0x80, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )

	PORT_START("IN5")
	PORT_DIPNAME( 0x01, 0x01, "5-0" )
	PORT_DIPSETTING(    0x01, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x02, 0x02, "5-1" )
	PORT_DIPSETTING(    0x02, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x04, 0x04, "5-2" )
	PORT_DIPSETTING(    0x04, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x08, 0x08, "5-3" )
	PORT_DIPSETTING(    0x08, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x10, 0x10, "5-4" )
	PORT_DIPSETTING(    0x10, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x20, 0x20, "5-5" )
	PORT_DIPSETTING(    0x20, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x40, 0x40, "5-6" )
	PORT_DIPSETTING(    0x40, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x80, 0x80, "5-7" )
	PORT_DIPSETTING(    0x80, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )

	PORT_START("IN6")
	PORT_BIT( 0xff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("IN7")
	PORT_BIT( 0xff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("GUN0")
	PORT_BIT( 0xffff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("GUN1")
	PORT_BIT( 0xffff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("GUN2")
	PORT_BIT( 0xffff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("GUN3")
	PORT_BIT( 0xffff, IP_ACTIVE_LOW, IPT_UNUSED )

	PORT_START("AN0")
	PORT_BIT( 0xffff, IP_ACTIVE_HIGH, IPT_UNUSED )

	PORT_START("AN1")
	PORT_BIT( 0xffff, IP_ACTIVE_HIGH, IPT_UNUSED )

	PORT_START("AN2")
	PORT_BIT( 0xffff, IP_ACTIVE_HIGH, IPT_UNUSED )

	PORT_START("AN3")
	PORT_BIT( 0xffff, IP_ACTIVE_HIGH, IPT_UNUSED )
INPUT_PORTS_END

// A blank NVRAM stops at boot with E150 BACKUPRAM UNFORMAT: going through
// the test menu once (test switch, then GAME MODE) formats it.
INPUT_PORTS_START( ppp2nd )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x01, 0x01, "DIP4" ) PORT_DIPLOCATION("SW:4")
	PORT_DIPSETTING( 0x01, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x02, 0x02, "DIP3" ) PORT_DIPLOCATION("SW:3")
	PORT_DIPSETTING( 0x02, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x04, 0x04, "DIP2" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x04, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x08, 0x08, "DIP1" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )

	PORT_MODIFY("IN3")
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_START1 ) PORT_NAME("OK Button")

	PORT_MODIFY("IN4")
	PORT_BIT( 0x04, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Left Button")
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Right Button")

	PORT_MODIFY("IN5")
	PORT_BIT(0x80, IP_ACTIVE_LOW, IPT_UNKNOWN ) // another OK button

	PORT_START("SENSOR1")
	PORT_BIT( 0x0007, IP_ACTIVE_HIGH, IPT_BUTTON3 )     // Sensor 0, 1, 2  (Sensor bar 1)
	PORT_BIT( 0x0038, IP_ACTIVE_HIGH, IPT_BUTTON4 )     // Sensor 3, 4, 5  (Sensor bar 2)
	PORT_BIT( 0x00c0, IP_ACTIVE_HIGH, IPT_BUTTON5 )     // Sensor 6, 7, 8  (Sensor bar 3)

	PORT_START("SENSOR2")
	PORT_BIT( 0x0001, IP_ACTIVE_HIGH, IPT_BUTTON5 )     // Sensor 6, 7, 8  (Sensor bar 3)
	PORT_BIT( 0x000e, IP_ACTIVE_HIGH, IPT_BUTTON6 )     // Sensor 9, 10,11 (Sensor bar 4)

	PORT_START("SENSOR3")
	PORT_BIT( 0x0007, IP_ACTIVE_HIGH, IPT_BUTTON7 )     // Sensor 12,13,14 (Sensor bar 5)
	PORT_BIT( 0x0038, IP_ACTIVE_HIGH, IPT_BUTTON8 )     // Sensor 15,16,17 (Sensor bar 6)
	PORT_BIT( 0x00c0, IP_ACTIVE_HIGH, IPT_BUTTON9 )     // Sensor 18,19,20 (Sensor bar 7)

	PORT_START("SENSOR4")
	PORT_BIT( 0x0001, IP_ACTIVE_HIGH, IPT_BUTTON9 )     // Sensor 18,19,20 (Sensor bar 7)
	PORT_BIT( 0x000e, IP_ACTIVE_HIGH, IPT_BUTTON10 )    // Sensor 21,22,23 (Sensor bar 8)
INPUT_PORTS_END

INPUT_PORTS_START( thrild2 )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x00, "Calibrate Controls On Boot" ) PORT_DIPLOCATION("SW:2") // Game crashes during boot when this is on
	PORT_DIPSETTING( 0x04, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x00, DEF_STR( No ) )
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN3")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Shift Down")

	PORT_MODIFY("IN4")
	PORT_BIT(0x01, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Shift Up")

	// TODO: normal type steering wheel (non-K type)
	PORT_MODIFY("AN0")
	PORT_BIT( 0x1ff, 0x000, IPT_PADDLE ) PORT_NAME("Steering Wheel") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN1")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL ) PORT_NAME("Gas Pedal") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN2")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL2 ) PORT_NAME("Brake Pedal") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE
INPUT_PORTS_END

INPUT_PORTS_START( gticlub2 )
	PORT_INCLUDE( thrild2 )

	// K-Type steering wheel
	PORT_MODIFY("AN0")
	PORT_BIT( 0x1ff, 0x000, IPT_PADDLE ) PORT_NAME("Steering Wheel") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN3")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL3 ) PORT_NAME("Handbrake Lever") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(100) PORT_KEYDELTA(50) PORT_REVERSE
INPUT_PORTS_END

INPUT_PORTS_START( gticlub2ea )
	PORT_INCLUDE( gticlub2 )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x02, 0x00, "DIP3" ) PORT_DIPLOCATION("SW:3") // This needs to be on or it asks for a password, parent doesn't care
	PORT_DIPSETTING( 0x02, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
INPUT_PORTS_END

INPUT_PORTS_START( boxingm )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x04, "Calibrate Pads On Boot" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x04, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x00, DEF_STR( No ) )

	PORT_MODIFY("IN4")
	PORT_BIT( 0x08, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Select L")
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Select R")
	// as attract claims, following two are for standing up on KO count
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_OTHER ) PORT_NAME("BodyPad L")

	PORT_MODIFY("IN5")
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_OTHER ) PORT_NAME("BodyPad R")
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_UNKNOWN ) // memory card check for boxingm (actually comms enable?)

	// the punch and head pads, read through the ADC0838
	PORT_START("PADS")
	PORT_BIT( 0x01, IP_ACTIVE_HIGH, IPT_BUTTON3 ) PORT_NAME("Punch Pad 1")
	PORT_BIT( 0x02, IP_ACTIVE_HIGH, IPT_BUTTON4 ) PORT_NAME("Punch Pad 2")
	PORT_BIT( 0x04, IP_ACTIVE_HIGH, IPT_BUTTON5 ) PORT_NAME("Punch Pad 3")
	PORT_BIT( 0x08, IP_ACTIVE_HIGH, IPT_BUTTON6 ) PORT_NAME("Punch Pad 4")
	PORT_BIT( 0x10, IP_ACTIVE_HIGH, IPT_BUTTON7 ) PORT_NAME("Head Pad")
INPUT_PORTS_END

INPUT_PORTS_START( jpark3 )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN3")
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_START2 )

	PORT_MODIFY("IN4")
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("P1 Gun Trigger") PORT_PLAYER(1)
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("P2 Gun Trigger") PORT_PLAYER(2)

	PORT_MODIFY("IN5")
	PORT_BIT( 0x0f, IP_ACTIVE_LOW, IPT_UNKNOWN )
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_SERVICE2 )
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_UNKNOWN )
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_OTHER ) PORT_NAME("Right Escape button")
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_OTHER ) PORT_NAME("Left Escape button")

	PORT_MODIFY("GUN0")
	PORT_BIT( 0x07ff, 0x2f8, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x00e0, 0x0510 ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(1)

	PORT_MODIFY("GUN1")
	PORT_BIT( 0x01ff, 0x0e7, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x0020, 0x01af) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(1)

	PORT_MODIFY("GUN2")
	PORT_BIT( 0x07ff, 0x2f8, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x00e0, 0x0510 ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(2)

	PORT_MODIFY("GUN3")
	PORT_BIT( 0x01ff, 0x0e7, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x0020, 0x01af) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(2)
INPUT_PORTS_END

INPUT_PORTS_START( p911 )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x00, DEF_STR( Flip_Screen ) ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x00, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x04, DEF_STR( No ) )
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN4")
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Gun Trigger")

	PORT_MODIFY("IN5")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_UNKNOWN ) // P2 SHT2 (checks and fails serial if pressed)
	PORT_BIT(0x80, IP_ACTIVE_LOW, IPT_UNKNOWN )

	// TODO: corrupted GFXs on calibration screen
	// GUN0/2 count along the native 512-pixel lines, which run vertically on
	// the portrait monitor, GUN1/3 the native 384 lines (right to left); no keys:
	// the arrow keys move the body for the sensor
	PORT_MODIFY("GUN0")
	PORT_BIT( 0x07ff, 0x2f8, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x00e0, 0x0510 ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_CODE_DEC(INPUT_CODE_INVALID) PORT_CODE_INC(INPUT_CODE_INVALID) PORT_PLAYER(1)

	PORT_MODIFY("GUN1")
	PORT_BIT( 0x01ff, 0x0e7, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x0020, 0x01af) PORT_REVERSE PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_CODE_DEC(INPUT_CODE_INVALID) PORT_CODE_INC(INPUT_CODE_INVALID) PORT_PLAYER(1)

	PORT_MODIFY("GUN2")
	PORT_BIT( 0x07ff, 0x2f8, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x00e0, 0x0510 ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_CODE_DEC(INPUT_CODE_INVALID) PORT_CODE_INC(INPUT_CODE_INVALID) PORT_PLAYER(2)

	PORT_MODIFY("GUN3")
	PORT_BIT( 0x01ff, 0x0e7, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x0020, 0x01af) PORT_REVERSE PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_CODE_DEC(INPUT_CODE_INVALID) PORT_CODE_INC(INPUT_CODE_INVALID) PORT_PLAYER(2)
INPUT_PORTS_END

INPUT_PORTS_START( p9112 )
	PORT_INCLUDE( p911 )

	PORT_MODIFY("IN2")
	// off, the game takes the body position from buttons instead of the
	// body sensor (and its boot check fails with SENSOR BAD (-1))
	PORT_DIPNAME( 0x08, 0x08, "Body Sensor / Memory Card Check" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )
	PORT_BIT( 0x20, IP_ACTIVE_HIGH, IPT_CUSTOM ) PORT_READ_LINE_MEMBER(FUNC(viper_state::ds2430_combined_r))
INPUT_PORTS_END

INPUT_PORTS_START( mfightc )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x01, 0x00, DEF_STR( Flip_Screen ) ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x00, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x01, DEF_STR( No ) )

	PORT_MODIFY("IN4")
	PORT_BIT(0x80, IP_ACTIVE_HIGH, IPT_UNKNOWN ) // If off, will get stuck after RTC OK

	PORT_MODIFY("IN5")
	PORT_BIT(0x80, IP_ACTIVE_LOW, IPT_UNKNOWN ) // if off tries to check UART

	// TODO: touchscreen
INPUT_PORTS_END

INPUT_PORTS_START( mocapglf )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN3")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_NAME("Select Up")

	PORT_MODIFY("IN4")
	PORT_BIT(0x01, IP_ACTIVE_LOW, IPT_BUTTON4 ) PORT_NAME("Select Down")
	PORT_BIT(0x04, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Select Left")
	PORT_BIT(0x10, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Select Right")
	PORT_DIPNAME( 0x40, 0x40, "Show Diagnostics On Boot" ) // Shows UART status, lamp status, and accelerometer values
	PORT_DIPSETTING( 0x00, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x40, DEF_STR( No ) )

	// TODO: placeholder, can be tested thru I/O check -> G-Sensor check
	// (is there missing GFXs for pitch/roll angle displays?)
	PORT_MODIFY("GUN0")
	PORT_BIT( 0xffff, 0x8000, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(Y, -1.0, 0.0, 0) PORT_MINMAX( 0x0000, 0xffff ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_NAME("Pitch Angle X")

	PORT_MODIFY("GUN1")
	PORT_BIT( 0xffff, 0x8000, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX(0x0000, 0xffff) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_NAME("Pitch Angle Y")

	PORT_MODIFY("GUN2")
	PORT_BIT( 0xffff, 0x8000, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(Y, -1.0, 0.0, 0) PORT_MINMAX( 0x0000, 0xffff ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_NAME("Roll Angle X")

	PORT_MODIFY("GUN3")
	PORT_BIT( 0xffff, 0x8000, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x0000, 0xffff ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_NAME("Roll Angle Y")
INPUT_PORTS_END

INPUT_PORTS_START( mocapb )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN4")
	PORT_BIT( 0x04, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Left Button")
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Right Button")

	PORT_MODIFY("IN5")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_UNKNOWN ) // P2 SHT2 (checks and fails serial if pressed)

	// the glove sensors, centred at rest
	PORT_START("GLOVE0")
	PORT_BIT( 0xff, 0x80, IPT_AD_STICK_Y ) PORT_NAME("Left Glove Front/Back") PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(50) PORT_KEYDELTA(10) PORT_PLAYER(1)

	PORT_START("GLOVE1")
	PORT_BIT( 0xff, 0x80, IPT_AD_STICK_X ) PORT_NAME("Left Glove Side") PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(50) PORT_KEYDELTA(10) PORT_PLAYER(1)

	PORT_START("GLOVE2")
	PORT_BIT( 0xff, 0x80, IPT_AD_STICK_Y ) PORT_NAME("Right Glove Front/Back") PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(50) PORT_KEYDELTA(10) PORT_PLAYER(2)

	PORT_START("GLOVE3")
	PORT_BIT( 0xff, 0x80, IPT_AD_STICK_X ) PORT_NAME("Right Glove Side") PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(50) PORT_KEYDELTA(10) PORT_PLAYER(2)

	PORT_START("GLOVE4")
	PORT_BIT( 0xff, 0x80, IPT_AD_STICK_Z ) PORT_NAME("Left Glove Vertical") PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(50) PORT_KEYDELTA(10) PORT_PLAYER(1)

	PORT_START("GLOVE5")
	PORT_BIT( 0xff, 0x80, IPT_AD_STICK_Z ) PORT_NAME("Right Glove Vertical") PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(50) PORT_KEYDELTA(10) PORT_PLAYER(2)
INPUT_PORTS_END

INPUT_PORTS_START( sscope_rifle )
	PORT_START("RIFLE_X")
	PORT_BIT( 0x7ff, 0x400, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX(0x000, 0x7ff) PORT_SENSITIVITY(35) PORT_KEYDELTA(15)

	PORT_START("RIFLE_Y")
	PORT_BIT( 0x7ff, 0x400, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x000, 0x7ff) PORT_SENSITIVITY(35) PORT_KEYDELTA(15)

	// looking through the scope: its screen as a lens over the main screen
	PORT_START("SCOPE")
	// the right mouse button too (MAME's mouse button 2; button 2 defaults to
	// mouse button 3, the middle one)
	PORT_BIT( 0x01, IP_ACTIVE_HIGH, IPT_BUTTON2 ) PORT_NAME("View Scope") PORT_CODE(KEYCODE_LALT) PORT_CODE(MOUSECODE_BUTTON2) PORT_CODE(MOUSECODE_BUTTON3) PORT_CODE(GUNCODE_BUTTON2)

	PORT_START("SCOPE_CFG")
	PORT_CONFNAME( 0x03, 0x00, "Scope View" )
	PORT_CONFSETTING( 0x00, "While View Scope is held" )
	PORT_CONFSETTING( 0x01, "Always" )
	PORT_CONFSETTING( 0x02, DEF_STR( Off ) )
INPUT_PORTS_END

INPUT_PORTS_START( sscopefh )
	PORT_INCLUDE( viper )
	PORT_INCLUDE( sscope_rifle )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x00, "DIP2" ) PORT_DIPLOCATION("SW:2") // Without this switched on, the screen will be static
	PORT_DIPSETTING( 0x04, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN3")
	// the usual coin inputs count nothing: the coin mech below gives the credits
	PORT_BIT( 0x04, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_BIT( 0x08, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_SERVICE2 ) PORT_NAME("Refill Key")
	PORT_BIT( 0x80, IP_ACTIVE_HIGH, IPT_OTHER ) PORT_NAME("Hopper") // causes hopper errors if pressed, TBD

	PORT_MODIFY("IN4")
	// the 1 and 2 pound coins on the usual coin 1 and coin 2 controls
	PORT_BIT( 0x02, IP_ACTIVE_LOW, IPT_COIN2 ) PORT_NAME("Credit 2 Pounds") // Currency probably changes between regions
	PORT_BIT( 0x08, IP_ACTIVE_LOW, IPT_COIN1 ) PORT_NAME("Credit 1 Pound") // Can be used in refill mode to insert coins into the hopper
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_COIN5 ) PORT_NAME("Credit 0.50 Pounds")
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Gun Trigger")
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_COIN6 ) PORT_NAME("Credit 0.20 Pounds")

	PORT_MODIFY("IN5")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_UNKNOWN ) // P2 SHT2 (checks and fails serial if pressed)
INPUT_PORTS_END

INPUT_PORTS_START( sogeki )
	PORT_INCLUDE( viper )
	PORT_INCLUDE( sscope_rifle )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN3")
	PORT_DIPNAME( 0x20, 0x00, "Cabinet Type" ) // must stay on E-Amusement for game to boot
	PORT_DIPSETTING(    0x20, DEF_STR( Normal ) )
	PORT_DIPSETTING(    0x00, "E-Amusement" )

	PORT_MODIFY("IN4")
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Gun Trigger")
INPUT_PORTS_END

INPUT_PORTS_START( sscopex )
	PORT_INCLUDE( sogeki )

	PORT_MODIFY("IN3")
	PORT_DIPNAME( 0x20, 0x20, "Cabinet Type" ) // must stay on Normal for game to boot
	PORT_DIPSETTING(    0x20, DEF_STR( Normal ) )
	PORT_DIPSETTING(    0x00, "E-Amusement" )
INPUT_PORTS_END

INPUT_PORTS_START( tsurugi )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN4")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Shot Button")

	PORT_MODIFY("IN5")
	PORT_BIT(0x20, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Foot Pedal")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_UNKNOWN ) // deluxe ID? memory card check?
												// if off tries to check UART & "lampo"/bleeder at POST
	PORT_BIT(0x80, IP_ACTIVE_LOW, IPT_OTHER ) PORT_NAME("Sensor Grip")
INPUT_PORTS_END

INPUT_PORTS_START( wcombat_common )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x01, 0x00, "DIP4" ) PORT_DIPLOCATION("SW:4")
	PORT_DIPSETTING( 0x01, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	PORT_DIPNAME( 0x02, 0x02, "Mirror Screen X" ) PORT_DIPLOCATION("SW:3")
	PORT_DIPSETTING( 0x00, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x02, DEF_STR( No ) )
	PORT_DIPNAME( 0x04, 0x04, "Mirror Screen Y" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x00, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x04, DEF_STR( No ) )
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN3")
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_START2 )

	PORT_MODIFY("IN4")
	PORT_DIPNAME( 0x04, 0x04, "Diag test enable" ) // possibly PL1 IPT_BUTTON4 sense
	PORT_DIPSETTING(    0x04, DEF_STR( Off ) )
	PORT_DIPSETTING(    0x00, DEF_STR( On ) )
	PORT_BIT( 0x10, IP_ACTIVE_HIGH, IPT_UNKNOWN ) // X flip screen
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("P1 Gun Trigger") PORT_PLAYER(1)
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("P2 Gun Trigger") PORT_PLAYER(2)
INPUT_PORTS_END

// two player cab using optical lightguns
INPUT_PORTS_START( wcombat2p )
	PORT_INCLUDE( wcombat_common )

	PORT_MODIFY("GUN0")
	PORT_BIT( 0x07ff, 0x2f8, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x00e0, 0x0510 ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(1)

	PORT_MODIFY("GUN1")
	PORT_BIT( 0x01ff, 0x0e7, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x0020, 0x01af) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(1)

	PORT_MODIFY("GUN2")
	PORT_BIT( 0x07ff, 0x2f8, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX( 0x00e0, 0x0510 ) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(2)

	PORT_MODIFY("GUN3")
	PORT_BIT( 0x01ff, 0x0e7, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x0020, 0x01af) PORT_SENSITIVITY(15) PORT_KEYDELTA(1) PORT_PLAYER(2)
INPUT_PORTS_END

// 4 player verion running on two viper pcbs networked using IR guns
INPUT_PORTS_START( wcombat4p )
	PORT_INCLUDE( wcombat_common )

	// on a linked (4 players) cabinet SW:2 selects the side, i.e. the LANC slot of this board
	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x04, "Mirror Screen Y / Linked Cabinet Side" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x04, "No / Players 1-2" )
	PORT_DIPSETTING( 0x00, "Yes / Players 3-4" )

	// sensed from the GMC22-PWB(L) LAN board linking the two boards of a 4 players cabinet:
	// run with -comm_localport/-comm_remotehost/-comm_remoteport set up as a ring between both
	PORT_MODIFY("IN4")
	PORT_CONFNAME( 0x10, 0x00, "Linked Cabinet (4 Players)" )
	PORT_CONFSETTING( 0x00, DEF_STR( No ) )
	PORT_CONFSETTING( 0x10, DEF_STR( Yes ) )

	// Specifically works in this version only
	PORT_MODIFY("IN5")
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_START4 )
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_START3 )
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("P4 Gun Trigger") PORT_PLAYER(4)
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("P3 Gun Trigger") PORT_PLAYER(3)

	// the rifles' other switches, read through the I/O board of the right board
	PORT_START("IOB")
	PORT_BIT( 0x000001, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("P4 Gun Option") PORT_PLAYER(4)
	PORT_BIT( 0x000002, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("P3 Gun Option") PORT_PLAYER(3)
	PORT_BIT( 0x000004, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("P2 Gun Option") PORT_PLAYER(2)
	PORT_BIT( 0x000008, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("P1 Gun Option") PORT_PLAYER(1)
	PORT_BIT( 0x0000f0, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_BIT( 0x000100, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_NAME("P4 Gun Shoulder Sensor") PORT_PLAYER(4)
	PORT_BIT( 0x000200, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_NAME("P3 Gun Shoulder Sensor") PORT_PLAYER(3)
	PORT_BIT( 0x000400, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_NAME("P2 Gun Shoulder Sensor") PORT_PLAYER(2)
	PORT_BIT( 0x000800, IP_ACTIVE_LOW, IPT_BUTTON3 ) PORT_NAME("P1 Gun Shoulder Sensor") PORT_PLAYER(1)
	PORT_BIT( 0x00f000, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_BIT( 0x010000, IP_ACTIVE_LOW, IPT_BUTTON4 ) PORT_NAME("P4 Gun Sense") PORT_PLAYER(4)
	PORT_BIT( 0x020000, IP_ACTIVE_LOW, IPT_BUTTON4 ) PORT_NAME("P3 Gun Sense") PORT_PLAYER(3)
	PORT_BIT( 0x040000, IP_ACTIVE_LOW, IPT_BUTTON4 ) PORT_NAME("P2 Gun Sense") PORT_PLAYER(2)
	PORT_BIT( 0x080000, IP_ACTIVE_LOW, IPT_BUTTON4 ) PORT_NAME("P1 Gun Sense") PORT_PLAYER(1)
	PORT_BIT( 0xf00000, IP_ACTIVE_LOW, IPT_UNUSED )

	// IR rifles, reported by the gun board on the second UART
	PORT_START("AIM0")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(1)
	PORT_START("AIM1")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(1)
	PORT_START("AIM2")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(2)
	PORT_START("AIM3")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(2)

	// players 3 and 4 on a linked cabinet, polled by its left board
	PORT_START("AIM4")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(3)
	PORT_START("AIM5")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(3)
	PORT_START("AIM6")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_X ) PORT_CROSSHAIR(X, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(4)
	PORT_START("AIM7")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_CROSSHAIR(Y, 1.0, 0.0, 0) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(4)
INPUT_PORTS_END

// the boards of a linked cabinet: both see the LAN board, SW:2 tells the sides apart
INPUT_PORTS_START( wcombat_link_left )
	PORT_INCLUDE( wcombat4p )

	// the game mirrors the left board's picture on a linked cabinet unless
	// this is set, and then also ignores the mirror DIP switches
	PORT_MODIFY("IN4")
	PORT_DIPNAME( 0x08, 0x00, "Screen Mirroring" )
	PORT_DIPSETTING( 0x00, "Off" )
	PORT_DIPSETTING( 0x08, "By Cabinet Side / DIP Switches" )
	PORT_CONFNAME( 0x10, 0x10, "Linked Cabinet (4 Players)" )
	PORT_CONFSETTING( 0x00, DEF_STR( No ) )
	PORT_CONFSETTING( 0x10, DEF_STR( Yes ) )

	// a lightgun's X spans both screens (0-511): players 1 and 2 aim at the
	// left one, players 3 and 4 at the right one; the game draws the sights
	PORT_MODIFY("AIM0")
	PORT_BIT( 0x1ff, 0x80, IPT_LIGHTGUN_X ) PORT_MINMAX(0x000, 0x1ff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(1)
	PORT_MODIFY("AIM1")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(1)
	PORT_MODIFY("AIM2")
	PORT_BIT( 0x1ff, 0x80, IPT_LIGHTGUN_X ) PORT_MINMAX(0x000, 0x1ff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(2)
	PORT_MODIFY("AIM3")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(2)
	PORT_MODIFY("AIM4")
	PORT_BIT( 0x1ff, 0x180, IPT_LIGHTGUN_X ) PORT_MINMAX(0x000, 0x1ff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(3)
	PORT_MODIFY("AIM5")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(3)
	PORT_MODIFY("AIM6")
	PORT_BIT( 0x1ff, 0x180, IPT_LIGHTGUN_X ) PORT_MINMAX(0x000, 0x1ff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(4)
	PORT_MODIFY("AIM7")
	PORT_BIT( 0xff, 0x80, IPT_LIGHTGUN_Y ) PORT_MINMAX(0x00, 0xff) PORT_SENSITIVITY(25) PORT_KEYDELTA(15) PORT_PLAYER(4)
INPUT_PORTS_END

// the right board's own buttons and rifle inputs are not wired
INPUT_PORTS_START( wcombat_link_right )
	PORT_INCLUDE( wcombat_link_left )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x00, "Mirror Screen Y / Linked Cabinet Side" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x04, "No / Players 1-2" )
	PORT_DIPSETTING( 0x00, "Yes / Players 3-4" )

	PORT_MODIFY("IN3")
	PORT_BIT( 0x10, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_BIT( 0x20, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_MODIFY("IN4")
	PORT_BIT( 0x40, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_BIT( 0x80, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_MODIFY("IN5")
	PORT_BIT( 0xf0, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_MODIFY("IOB")
	PORT_BIT( 0xffffff, IP_ACTIVE_LOW, IPT_UNUSED )
	PORT_MODIFY("AIM0")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM1")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM2")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM3")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM4")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM5")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM6")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
	PORT_MODIFY("AIM7")
	PORT_BIT( 0xff, 0x80, IPT_UNUSED )
INPUT_PORTS_END

INPUT_PORTS_START( wcombat_link )
INPUT_PORTS_END

INPUT_PORTS_START( xtrial )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	PORT_DIPNAME( 0x04, 0x00, "Calibrate Controls On Boot" ) PORT_DIPLOCATION("SW:2") // Game crashes during boot when this is on
	PORT_DIPSETTING( 0x04, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x00, DEF_STR( No ) )
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1") // Crashes at 45% when card checks are enabled
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN3")
	PORT_BIT(0x40, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Shift Down")

	PORT_MODIFY("IN4")
	PORT_BIT(0x01, IP_ACTIVE_LOW, IPT_BUTTON2 ) PORT_NAME("Shift Up")

	// virtually identical to gticlub
	PORT_MODIFY("AN0")
	PORT_BIT( 0x1ff, 0x000, IPT_PADDLE ) PORT_NAME("Steering Wheel") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN1")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL ) PORT_NAME("Gas Pedal") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN2")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL2 ) PORT_NAME("Brake Pedal") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN3")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL3 ) PORT_NAME("Handbrake Lever") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(100) PORT_KEYDELTA(50) PORT_REVERSE
INPUT_PORTS_END

// A blank NVRAM stops at boot with DEVICE ERROR / STEERING WHEEL: the game
// loads the wheel's travel from backup memory, saved by I/O CALIBRATE in the
// test menu (turn fully left, then right), and wants the clock set in BOOK
// KEEPING.  The steering motor is the byte at 0xffe20000 (bit 7 on, bit 4
// direction, bits 0-3 torque).
INPUT_PORTS_START( code1d )
	PORT_INCLUDE( viper )

	PORT_MODIFY("IN2")
	// Unknown, but without this set the game won't display anything besides a blue screen
	PORT_DIPNAME( 0x01, 0x00, "DIP4" ) PORT_DIPLOCATION("SW:4")
	PORT_DIPSETTING( 0x01, DEF_STR( Off ) )
	PORT_DIPSETTING( 0x00, DEF_STR( On ) )
	// needs it to be on otherwise analog inputs won't work in gameplay
	PORT_DIPNAME( 0x04, 0x04, "Calibrate Controls On Boot" ) PORT_DIPLOCATION("SW:2")
	PORT_DIPSETTING( 0x04, DEF_STR( Yes ) )
	PORT_DIPSETTING( 0x00, DEF_STR( No ) )
	PORT_DIPNAME( 0x08, 0x00, "Memory Card Check On Boot" ) PORT_DIPLOCATION("SW:1")
	PORT_DIPSETTING( 0x08, DEF_STR( On ) )
	PORT_DIPSETTING( 0x00, DEF_STR( Off ) )

	PORT_MODIFY("IN4")
	PORT_BIT( 0x01, IP_ACTIVE_LOW, IPT_BUTTON1 ) PORT_NAME("Action Button")

	PORT_MODIFY("AN0")
	PORT_BIT( 0x1ff, 0x000, IPT_PADDLE ) PORT_NAME("Steering Wheel") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN1")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL ) PORT_NAME("Gas Pedal") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE

	PORT_MODIFY("AN2")
	PORT_BIT( 0x1ff, 0x000, IPT_PEDAL2 ) PORT_NAME("Brake Pedal") PORT_MINMAX(0x101,0x0ff) PORT_SENSITIVITY(50) PORT_KEYDELTA(50) PORT_REVERSE
INPUT_PORTS_END

/*****************************************************************************/

template <typename Base>
void viper_board<Base>::lanc_int(int state)
{
	if (state)
		mpc8240_interrupt(MPC8240_IRQ1);
}

template <typename Base>
void viper_board<Base>::uart_int(int state)
{
	if (state)
		mpc8240_interrupt(MPC8240_IRQ2);
}

template <typename Base>
void viper_board<Base>::voodoo_vblank(int state)
{
	if (state)
	{
		widescreen_update();
		mpc8240_interrupt(MPC8240_IRQ0);
	}
}

namespace {

// PowerPC encodings for the widescreen patch
constexpr uint32_t ppc_fmuls(int d, int a, int c) { return (59U << 26) | (d << 21) | (a << 16) | (c << 6) | (25 << 1); }
constexpr uint32_t ppc_fneg(int d, int b) { return (63U << 26) | (d << 21) | (b << 11) | (40 << 1); }
constexpr uint32_t ppc_stfs(int s, int d, int a) { return (52U << 26) | (s << 21) | (a << 16) | (d & 0xffff); }
constexpr uint32_t ppc_lfs(int s, int d, int a) { return (48U << 26) | (s << 21) | (a << 16) | (d & 0xffff); }
constexpr uint32_t ppc_lis(int d, int i) { return (15U << 26) | (d << 21) | (i & 0xffff); }
constexpr uint32_t ppc_fmul(int d, int a, int c) { return (63U << 26) | (d << 21) | (a << 16) | (c << 6) | (25 << 1); }
constexpr uint32_t ppc_lfd(int s, int d, int a) { return (50U << 26) | (s << 21) | (a << 16) | (d & 0xffff); }
constexpr uint32_t ppc_fmr(int d, int b) { return (63U << 26) | (d << 21) | (b << 11) | (72 << 1); }
constexpr uint32_t ppc_b(uint32_t from, uint32_t to) { return (18U << 26) | ((to - from) & 0x03fffffc); }

// the patch: code and constant in work RAM the games leave empty, between
// the exception vectors and the program (with memory added outside the work
// RAM for them, at 0x02000000 or 0xfe100000, the game stops on its blue boot
// screen); the code for each patched site, 0x40 bytes apart, then the factor
constexpr uint32_t WIDESCREEN_CAVE = 0x00003600;
constexpr int WIDESCREEN_CAVES = 2;
constexpr uint32_t WIDESCREEN_FACTOR = WIDESCREEN_CAVE + 0x80;

// the end of the camera setup of Thrill Drive 2, the tangent of the field
// of view in f1, the near plane in f4 and the viewport shape (h/w) in f0:
//     stfs  f8, 0x3c(r30)     tangent times the previous shape: vertical
//     ...
//     fmuls f2, f1, f4        <- site: right = tangent * near
//     fneg  f1, f2            left
//     fmuls f4, f0, f2        top = shape * right
//     stfs  f0, 0x40(r30)
//     fneg  f3, f4            bottom
//     bl    <frustum planes>
// (the horizontal tangent is stored at 0x34 and 0x38 before the site)
constexpr uint32_t WIDESCREEN_SIGNATURE[5] = { ppc_fmuls(2, 1, 4), ppc_fneg(1, 2), ppc_fmuls(4, 0, 2), ppc_stfs(0, 0x40, 30), ppc_fneg(3, 4) };
constexpr uint32_t WIDESCREEN_VERTICAL = ppc_stfs(8, 0x3c, 30);

// the projection setup of GTI Club 2 (the camera has the fields of the one of
// Thrill Drive 2, the frustum is set as with OpenGL):
//     lfs   f30, 0x24(r31)    near plane
//     lfs   f1, 0x34(r31)     tangent of the field of view
//     lfs   f0, 0x40(r31)     viewport shape (h/w)
//     fmuls f29, f30, f1      right = near * tangent
//     fmuls f31, f29, f0      top = right * shape
//     bl    <matrix mode>
//     bl    <load identity>
//     fmr   f2, f29           <- site: right
//     lfs   f6, 0x28(r31)     far plane
//     fmr   f4, f31           top
//     ...
//     fneg  f1, f29           left
//     fneg  f3, f31           bottom
//     bl    <frustum>
constexpr uint32_t WIDESCREEN_GTICLUB2[10] = {
		ppc_lfs(30, 0x24, 31), ppc_lfs(1, 0x34, 31), ppc_lfs(0, 0x40, 31), ppc_fmuls(29, 30, 1), ppc_fmuls(31, 29, 0),
		0, 0, ppc_fmr(2, 29), ppc_lfs(6, 0x28, 31), ppc_fmr(4, 31) };
constexpr int WIDESCREEN_GTICLUB2_SITE = 7;

// the cameras of Xtrial Racing are set by one function (rX: the camera, its
// frustum in doubles, called twice):
//     bl    <matrix mode>
//     bl    <load identity>
//     lfd   f5, 0xa0(rX)      near plane
//     lfd   f6, 0xa8(rX)      far plane
//     stfd  f5, 0x38(r1)
//     stfd  f6, 0x40(r1)
//     lfd   f1, 0x80(rX)      <- site: left
//     lfd   f2, 0x88(rX)      right
//     lfd   f3, 0x90(rX)      bottom
//     lfd   f4, 0x98(rX)      top
//     bl    <frustum>
template <typename Word>
bool widescreen_is_xtrial(Word const &word)
{
	int const r = (word(0) >> 16) & 31;
	return (word(-6) & 0xfc000001) == 0x48000001 && (word(-5) & 0xfc000001) == 0x48000001
			&& word(-4) == ppc_lfd(5, 0xa0, r) && word(-3) == ppc_lfd(6, 0xa8, r) && word(-2) == 0xd8a10038 && word(-1) == 0xd8c10040
			&& word(0) == ppc_lfd(1, 0x80, r) && word(1) == ppc_lfd(2, 0x88, r) && word(2) == ppc_lfd(3, 0x90, r) && word(3) == ppc_lfd(4, 0x98, r)
			&& (word(4) & 0xfc000001) == 0x48000001;
}

} // anonymous namespace

template <typename Base>
void viper_board<Base>::widescreen_start()
{
	char const *const name = machine().system().name;
	if (!strncmp(name, "thrild2", 7))
		m_widescreen_game = widescreen_game::THRILLD2;
	else if (!strncmp(name, "gticlub2", 8))
		m_widescreen_game = widescreen_game::GTICLUB2;
	else if (!strncmp(name, "xtrial", 6))
		m_widescreen_game = widescreen_game::XTRIAL;
	else
		return;
	if (!machine().options().bool_value(OPTION_WIDESCREEN))
		return;
	m_widescreen = std::make_unique<hires3d_output>(*m_screen);
	m_widescreen->allow_anamorphic(true);
	if (!m_widescreen->anamorphic())
		m_widescreen.reset();
}

template <typename Base>
void viper_board<Base>::widescreen_update()
{
	if (!m_widescreen)
		return;
	address_space &space = m_maincpu->space(AS_PROGRAM);
	float const factor = m_widescreen->wide_factor();
	auto const cave = [] (int i) { return WIDESCREEN_CAVE + i * 0x40; };
	auto const write_cave = [this, &space, factor] (uint32_t site, uint32_t cave)
	{
		std::vector<uint32_t> code;
		switch (m_widescreen_game)
		{
		case widescreen_game::THRILLD2:
			// right and top from the tangent as the game does, then the
			// tangent and right times the widening: the view gets wider, not
			// taller
			code = {
					ppc_fmuls(2, 1, 4),                         // right = tangent * near
					ppc_fmuls(4, 0, 2),                         // top = shape * right
					ppc_lis(11, WIDESCREEN_FACTOR >> 16),
					ppc_lfs(9, WIDESCREEN_FACTOR & 0xffff, 11),
					ppc_fmuls(1, 1, 9),                         // tangent * widening
					ppc_stfs(1, 0x34, 30),
					ppc_stfs(1, 0x38, 30),
					ppc_fmuls(2, 2, 9),                         // right * widening
					ppc_fneg(1, 2),
					ppc_stfs(0, 0x40, 30),
					ppc_fneg(3, 4),
					ppc_b(cave + 11 * 4, site + 20) };          // back to the call
			break;
		case widescreen_game::GTICLUB2:
			// right times the widening before the frustum is set: the top
			// was taken from the right before
			code = {
					ppc_lis(11, WIDESCREEN_FACTOR >> 16),
					ppc_lfs(9, WIDESCREEN_FACTOR & 0xffff, 11),
					ppc_fmuls(29, 29, 9),                       // right * widening
					ppc_fmr(2, 29),
					ppc_b(cave + 4 * 4, site + 4) };            // back after the site
			break;
		case widescreen_game::XTRIAL:
		{
			// left and right of the camera times the widening, for the
			// frustum only
			int const r = (space.read_dword(site + 4) >> 16) & 31;
			code = {
					ppc_lfd(1, 0x80, r),                        // left
					ppc_lfd(2, 0x88, r),                        // right
					ppc_lis(11, WIDESCREEN_FACTOR >> 16),
					ppc_lfs(9, WIDESCREEN_FACTOR & 0xffff, 11),
					ppc_fmul(1, 1, 9),                          // left * widening
					ppc_fmul(2, 2, 9),                          // right * widening
					ppc_b(cave + 6 * 4, site + 8) };            // back after both
			break;
		}
		}
		for (size_t i = 0; i < code.size(); i++)
			if (space.read_dword(cave + i * 4) != code[i])
				space.write_dword(cave + i * 4, code[i]);
		if (space.read_dword(WIDESCREEN_FACTOR) != std::bit_cast<uint32_t>(factor))
			space.write_dword(WIDESCREEN_FACTOR, std::bit_cast<uint32_t>(factor));
	};

	// patched: the code is written again if the game wrote over it
	bool patched = !m_widescreen_sites.empty();
	for (int i = 0; patched && (i < int(m_widescreen_sites.size())); i++)
		patched = space.read_dword(m_widescreen_sites[i]) == ppc_b(m_widescreen_sites[i], cave(i));
	if (patched)
	{
		for (int i = 0; i < int(m_widescreen_sites.size()); i++)
			write_cave(m_widescreen_sites[i], cave(i));
		return;
	}

	// the program is loaded from the card: looked for once a second until
	// it is there, and again if it is loaded again
	m_widescreen_sites.clear();
	if (m_widescreen_wait-- > 0)
		return;
	m_widescreen_wait = 60;
	auto const word = [this] (uint32_t a) { uint64_t const w = m_workram[a >> 3]; return uint32_t((a & 4) ? w : (w >> 32)); };
	std::vector<uint32_t> sites;
	for (uint32_t a = 0x40; (a < 0x400000) && (int(sites.size()) < WIDESCREEN_CAVES); a += 4)
	{
		bool found = false;
		switch (m_widescreen_game)
		{
		case widescreen_game::THRILLD2:
			found = (word(a) == WIDESCREEN_SIGNATURE[0]) && (word(a + 4) == WIDESCREEN_SIGNATURE[1]) && (word(a + 8) == WIDESCREEN_SIGNATURE[2])
					&& (word(a + 12) == WIDESCREEN_SIGNATURE[3]) && (word(a + 16) == WIDESCREEN_SIGNATURE[4])
					&& ((word(a + 20) & 0xfc000003) == 0x48000001) && (word(a - 16) == WIDESCREEN_VERTICAL);
			break;
		case widescreen_game::GTICLUB2:
			found = true;
			for (int i = 0; found && (i < int(std::size(WIDESCREEN_GTICLUB2))); i++)
			{
				// (0 in the signature: a call)
				uint32_t const w = word(a + (i - WIDESCREEN_GTICLUB2_SITE) * 4);
				found = WIDESCREEN_GTICLUB2[i] ? (w == WIDESCREEN_GTICLUB2[i]) : ((w & 0xfc000001) == 0x48000001);
			}
			break;
		case widescreen_game::XTRIAL:
			found = widescreen_is_xtrial([&word, a] (int i) { return word(a + i * 4); });
			break;
		}
		if (found)
		{
			sites.push_back(a);
			if (m_widescreen_game != widescreen_game::XTRIAL)
				break;
		}
	}

	for (int i = 0; i < int(sites.size()); i++)
	{
		write_cave(sites[i], cave(i));
		space.write_dword(sites[i], ppc_b(sites[i], cave(i)));
		osd_printf_verbose("viper: -widescreen, camera setup patched at %08x (field of view %.3f times wider)\n", sites[i], factor);
	}
	m_widescreen_sites = sites;
}

template <typename Base>
void viper_board<Base>::voodoo_pciint(int state)
{
	if (state)
		mpc8240_interrupt(MPC8240_IRQ4);
}

template <typename Base>
TIMER_DEVICE_CALLBACK_MEMBER(viper_board<Base>::sound_timer_callback)
{
	if (!m_sound_irq_enabled)
	{
		// If IRQ3 is triggered too soon into the boot process then it'll freeze on the blue boot screen.
		return;
	}

	mpc8240_interrupt(MPC8240_IRQ3);

	// Get samples from memory
	int32_t* samplePtr = (int32_t*)(m_workram + (m_sound_buffer_offset >> 3));
	for (int i = 0; i < 2; i++)
	{
		m_dmadac[i]->transfer(
			i,
			1,
			2,
			0x800 / 4 / 2, // Each buffer is 0x800 bytes in size, containing stereo 32-bit audio
			samplePtr
		);
	}

	m_sound_buffer_offset ^= 0x800;
}

template <typename Base>
void viper_board<Base>::board_start()
{
	mpc8240_epic_init();

	m_i2c.timer = timer_alloc(FUNC(viper_board::i2c_timer_callback), this);

	/* set conservative DRC options */
	m_maincpu->ppcdrc_set_options(PPCDRC_COMPATIBLE_OPTIONS);

	// Idle loops: charge extra cycles on each pass so a game waiting for an
	// interrupt costs less host time.  The DRC only applies a hotspot when the
	// opcode at that PC matches, so a wrong address for a clone is harmless.
	static const struct { const char *name; offs_t pc; uint32_t opcode; uint32_t cycles; } idle_loops[] =
	{
		{ "gticlub2", 0x00045ebc, 0x33180001, 250 }, // OS task dispatcher, 6 slots
		{ "thrild2",  0x0004c1e4, 0x33180001, 250 }, // same dispatcher
		{ "jpark3",   0x000b13cc, 0x33180001, 250 }, // same dispatcher
		{ "code1d",   0x000a2578, 0x881e000e, 200 }, // lbz/extsb./bne flag poll
		{ "sscopex",  0x000b1eb8, 0x881f000b, 200 }, // lbz/extsb./beq flag poll
		{ "sscopefh", 0x010ada08, 0x2c030000, 200 }, // bl status / cmpi / beq poll
		{ "p911",     0x0000f14c, 0x48000000, 200 }, // b . waiting for an interrupt
		{ "p9112",    0x0100edf8, 0x48000000, 200 }, // b . waiting for an interrupt
		{ "wcombat",  0x0100ee34, 0x48000000, 200 }, // b . waiting for an interrupt
	};
	for (const auto &l : idle_loops)
		if (!strcmp(machine().system().name, l.name) || !strcmp(machine().system().parent, l.name))
			m_maincpu->ppcdrc_add_hotspot(l.pc, l.opcode, l.cycles);

	/* configure fast RAM regions for DRC */
	m_maincpu->ppcdrc_add_fastram(0x00000000, 0x00ffffff, false, m_workram);
	m_maincpu->ppcdrc_add_fastram(0x01000000, 0x01ffffff, false, m_workram); // the mirror, where some games run (p9112, sscopefh)

	widescreen_start();

	save_item(NAME(m_pad_drive));
	save_item(NAME(m_pad_drive_raw));
	save_item(NAME(m_pad_level));
	save_item(NAME(m_pad_time));
	save_item(NAME(m_cf_card_ide));
	save_item(NAME(m_unk_serial_bit_w));
	save_item(NAME(m_unk_serial_cmd));
	save_item(NAME(m_unk_serial_data));
	save_item(NAME(m_unk_serial_data_r));
	save_item(NAME(m_unk_serial_regs));
	save_item(NAME(m_sound_buffer_offset));
	save_item(NAME(m_sound_irq_enabled));

	save_item(NAME(m_epic.iack));
	save_item(NAME(m_epic.eicr)); // written but never used
	save_item(NAME(m_epic.svr));
	save_item(NAME(m_epic.active_irq));

	save_item(NAME(m_i2c.adr));
	save_item(NAME(m_i2c.fdr));
	save_item(NAME(m_i2c.dffsr));
	save_item(NAME(m_i2c.cr));
	save_item(NAME(m_i2c.sr));
	save_item(NAME(m_i2c.state));

	save_item(STRUCT_MEMBER(m_epic.irq, vector));
	save_item(STRUCT_MEMBER(m_epic.irq, priority));
	save_item(STRUCT_MEMBER(m_epic.irq, destination)); // written but never read
	save_item(STRUCT_MEMBER(m_epic.irq, active));
	save_item(STRUCT_MEMBER(m_epic.irq, pending));
	save_item(STRUCT_MEMBER(m_epic.irq, mask));

	save_item(STRUCT_MEMBER(m_epic.global_timer, base_count));
	save_item(STRUCT_MEMBER(m_epic.global_timer, enable));

	m_unk_serial_bit_w = 0;
	std::fill(std::begin(m_unk_serial_regs), std::end(m_unk_serial_regs), 0);

	// Silent Scope: the rifle ADC replaces the motor port and the status byte;
	// EX and Sogeki clock it with the second UART's DTR
	if (m_rifle_x.found() && m_rifle_y.found())
	{
		m_rifle_dtr_clock = strcmp(machine().system().name, "sscopefh") != 0;

		// at 60 Hz, as in the other emulators of the cabinet (the timing the
		// game programs gives 57.6-58.1 Hz)
		m_voodoo->set_forced_refresh(60.0);

		// Silent Scope EX's briefing waits for the Voodoo more than a frame
		// allows at the cost MAME gives its pixels (one clock each, 132 MHz;
		// the PLL sets 125 MHz) and drops to 15 frames per second, while
		// Fortune Hunter shows the same scene at 30: the chip runs faster
		m_voodoo->set_unscaled_clock(200'000'000);
		address_space &space = m_maincpu->space(AS_PROGRAM);
		space.install_write_handler(0xffe20000, 0xffe20007, emu::rw_delegate(*this, FUNC(viper_board::rifle_adc_w)), 0xff00000000000000U);
		space.install_read_handler(0xffe28000, 0xffe28007, emu::rw_delegate(*this, FUNC(viper_board::rifle_adc_r)), 0xff00000000000000U);
		save_item(STRUCT_MEMBER(m_rifle_adc, selected));
		save_item(STRUCT_MEMBER(m_rifle_adc, di));
		save_item(STRUCT_MEMBER(m_rifle_adc, sclk));
		save_item(STRUCT_MEMBER(m_rifle_adc, dout));
		save_item(STRUCT_MEMBER(m_rifle_adc, ready));
		save_item(STRUCT_MEMBER(m_rifle_adc, instruction));
		save_item(STRUCT_MEMBER(m_rifle_adc, instruction_bits));
		save_item(STRUCT_MEMBER(m_rifle_adc, output_bits));
		save_item(STRUCT_MEMBER(m_rifle_adc, output));
	}
}


/*
    Silent Scope rifle ADC (ADC12138), bit-banged by the game:

    0xffe20000 (write)  bit 6  chip selected (high)          Fortune Hunter
                        bit 5  data in, inverted
                        bit 4  serial clock, inverted
                    or  bit 5  data in, inverted             EX, Sogeki
                        bit 4  chip selected (high)
    UART 2 DTR                 serial clock                  EX, Sogeki
    0xffe28000 (read)   bit 2  data out
                        bit 0  ready

    An instruction is 8 bits shifted in on rising clock edges while selected;
    it is decoded when the chip is deselected. 0x80-0xf0 (low nibble 0)
    converts a multiplexer address (12 bits and sign, MSB first), which is
    shifted out on the falling clock edges of the next transaction; 0x0c
    reads the status, the others configure the chip. Channel 0 is the rifle
    X, channel 1 its Y (up is high), 1..2047 over the screen.
*/

template <typename Base>
u16 viper_board<Base>::rifle_adc_channel(int channel)
{
	if (channel == 0)
		return std::max<u16>(m_rifle_x->read() & 0x7ff, 1);
	if (channel == 1)
		return std::max<u16>(0x7ff - (m_rifle_y->read() & 0x7ff), 1);
	return 0;
}

template <typename Base>
void viper_board<Base>::rifle_adc_decode()
{
	// multiplexer address to channel, as the single-ended inputs are numbered
	static constexpr u8 s_channel[8] = { 0, 2, 4, 6, 1, 3, 5, 7 };
	u8 const op = m_rifle_adc.instruction;
	if (op == 0x0c)
		m_rifle_adc.output = 0;
	else if ((op >= 0x80) && !(op & 0x0f))
		m_rifle_adc.output = rifle_adc_channel(s_channel[(op >> 4) - 8]) & 0x1fff;
	else if (((op & 0xfd) != 0x08) && (op != 0x0e) && (op != 0x0f) && (op != 0x8d))
		LOG("rifle ADC: unsupported instruction %02x\n", op);
	m_rifle_adc.ready = 1;
}

template <typename Base>
void viper_board<Base>::rifle_adc_w(u8 data)
{
	auto &adc = m_rifle_adc;
	adc.di = BIT(~data, 5);

	// chip select: a transaction starts, or ends with its instruction
	u8 const selected = BIT(data, m_rifle_dtr_clock ? 4 : 6);
	if (selected != adc.selected)
	{
		adc.selected = selected;
		if (selected)
		{
			adc.instruction = 0;
			adc.instruction_bits = 0;
			adc.output_bits = 0;
			adc.dout = BIT(adc.output, 12);
		}
		else if (adc.instruction_bits == 8)
			rifle_adc_decode();
	}

	if (!m_rifle_dtr_clock)
		rifle_adc_clock(BIT(~data, 4));
}

template <typename Base>
void viper_board<Base>::rifle_dtr_w(int state)
{
	// the line is low while MCR bit 0 is set: the clock is high
	if (m_rifle_dtr_clock)
		rifle_adc_clock(state ? 0 : 1);
}

template <typename Base>
void viper_board<Base>::rifle_adc_clock(u8 sclk)
{
	auto &adc = m_rifle_adc;

	// instruction bits in on the rising edges, result bits out on the falling ones
	if (sclk != adc.sclk)
	{
		adc.sclk = sclk;
		if (adc.selected && sclk && (adc.instruction_bits < 8))
		{
			adc.instruction = (adc.instruction << 1) | adc.di;
			adc.instruction_bits++;
		}
		else if (adc.selected && !sclk && (adc.output_bits < 12))
		{
			adc.output_bits++;
			adc.dout = BIT(adc.output, 12 - adc.output_bits);
		}
	}
}

template <typename Base>
u8 viper_board<Base>::rifle_adc_r()
{
	return (m_rifle_adc.dout << 2) | m_rifle_adc.ready;
}

template <typename Base>
void viper_board<Base>::board_reset()
{
	mpc8240_epic_reset();

	m_i2c.state = I2C_STATE_ADDRESS_CYCLE;
	m_i2c.timer->reset();

	ide_hdd_device *hdd = m_ata->subdevice<ata_slot_device>("0")->subdevice<ide_hdd_device>("hdd");
	uint16_t *identify_device = hdd->identify_device_buffer();

	// Viper expects these settings or the BIOS fails
	identify_device[51] = 0x0200;           /* 51: PIO data transfer cycle timing mode */
	identify_device[67] = 0x00f0;           /* 67: minimum PIO transfer cycle time without flow control */

	m_sound_buffer_offset = 0xfff800; // The games swap between 0xfff800 and 0xfff000 every IRQ3 call
	m_sound_irq_enabled = false;

	for (int i = 0; i < 2; i++)
	{
		m_dmadac[i]->initialize_state();
		m_dmadac[i]->set_frequency(44100);
		m_dmadac[i]->enable(1);
	}

	m_ds2430->data_w(1);
	if (m_ds2430_ext.found())
		m_ds2430_ext->data_w(1);
}

template <typename Base>
void viper_board<Base>::viper(machine_config &config)
{
	/* basic machine hardware */
	MPC8240(config, m_maincpu, PCI_CLOCK * 6); // 200 Mhz
	m_maincpu->set_bus_frequency(PCI_CLOCK * 2); // TODO: x2 for AGP, Epic gets x1
	m_maincpu->set_addrmap(AS_PROGRAM, &viper_board::viper_map);

	DS2430A(config, m_ds2430);

	PCI_ROOT(config, "pci");
	VIPER_HOST(config, "pci:00.0");
	VIPER_VOODOO3_PCI(config, "pci:0c.0");

	ATA_INTERFACE(config, m_ata).options(ata_devices, "hdd", nullptr, true);

	PC16552D(config, "duart_com");
	// TODO: unverified clocks and channel types, likely connects to sensor motion based games
	NS16550(config, "duart_com:chan0", XTAL(19'660'800));
	ns16550_device &chan1(NS16550(config, "duart_com:chan1", XTAL(19'660'800)));
	chan1.out_int_callback().set(FUNC(viper_board::uart_int));
	chan1.out_dtr_callback().set(FUNC(viper_board::rifle_dtr_w));    // Silent Scope EX rifle ADC clock

	K056230_VIPER(config, m_lanc, 0U);
	m_lanc->irq_cb().set(FUNC(viper_board::lanc_int));

	VOODOO_3(config, m_voodoo, voodoo_3_device::NOMINAL_CLOCK);
	m_voodoo->set_fbmem(8); // TODO: should be 16, implement VMI_DATA_5 strapping pin in Voodoo 3 core instead
	m_voodoo->set_screen("screen");
	m_voodoo->set_cpu("maincpu");
	m_voodoo->set_status_cycles(1000); // optimization to consume extra cycles when polling status
	m_voodoo->vblank_callback().set(FUNC(viper_board::voodoo_vblank));
	m_voodoo->pciint_callback().set(FUNC(viper_board::voodoo_pciint));

	/* video hardware */
	screen_device &screen(SCREEN(config, "screen"));
	// Screeen size and timing is re-calculated later in voodoo card
	screen.set_refresh_hz(60);
	screen.set_size(1024, 768);
	screen.set_visarea(0, 1024 - 1, 0, 768 - 1);
	screen.set_screen_update(FUNC(viper_board::screen_update));

	PALETTE(config, "palette").set_entries(65536);

	/* sound hardware */
	SPEAKER(config, "speaker", 2).front();
	DMADAC(config, "dacl").add_route(ALL_OUTPUTS, "speaker", 1.0, 0);
	DMADAC(config, "dacr").add_route(ALL_OUTPUTS, "speaker", 1.0, 1);

	M48T58(config, "m48t58");

	// Each IRQ3 will update the data buffers with 256 samples, and the playback rate is always 44100hz.
	// The frequency is picked such that the DMADAC buffer should never overflow or underflow.
	// Note that adjusting this value has gameplay consequences for ppp2nd: the gameplay's note and animation timings are tied directly to values updated using IRQ3,
	// so having IRQ3 trigger too quickly or too slowly will mean that the gameplay will either be too fast or too slow.
	TIMER(config, "sound_timer").configure_periodic(FUNC(viper_board::sound_timer_callback), attotime::from_hz(44100.0 / 256));
}

template <typename Base>
void viper_board<Base>::viper_ppp(machine_config &config)
{
	viper(config);
	m_maincpu->set_addrmap(AS_PROGRAM, &viper_board::viper_ppp_map);
}

// mocapb / p911 alt speaker config
template <typename Base>
void viper_board<Base>::viper_fullbody(machine_config &config)
{
	viper(config);
	config.device_remove("speaker");
	SPEAKER(config, "speaker", 2).front_center(0).rear_center(1);
	DMADAC(config.replace(), "dacl").add_route(ALL_OUTPUTS, "speaker", 1.0, 0);
	DMADAC(config.replace(), "dacr").add_route(ALL_OUTPUTS, "speaker", 1.0, 1);
}

template <typename Base>
template <u8 Region>
void viper_board<Base>::viper_p911(machine_config &config)
{
	viper_fullbody(config);
	m_maincpu->set_addrmap(AS_PROGRAM, &viper_board::viper_serial_boards_map);

	// the sensor board talks to UART A
	P911_SENSOR(config, m_p911_sensor, XTAL(19'660'800));
	m_p911_sensor->set_timekeeper("m48t58");
	m_p911_sensor->set_region(Region);
	ns16550_device &chan0 = *this->template subdevice<ns16550_device>("duart_com:chan0");
	chan0.out_tx_callback().set(m_p911_sensor, FUNC(p911_sensor_device::rxd_w));
	m_p911_sensor->txd_handler().set(chan0, FUNC(ns16550_device::rx_w));

	// the body sensor talks to UART B
	P911_BODY_SENSOR(config, m_p911_body, XTAL(19'660'800));
	ns16550_device &chan1 = *this->template subdevice<ns16550_device>("duart_com:chan1");
	chan1.out_tx_callback().set(m_p911_body, FUNC(p911_body_sensor_device::rxd_w));
	m_p911_body->txd_handler().set(chan1, FUNC(ns16550_device::rx_w));
	chan1.out_rts_callback().set(m_p911_body, FUNC(p911_body_sensor_device::rts_w));
}

template <typename Base>
void viper_board<Base>::viper_mfightc(machine_config &config)
{
	viper(config);
	m_maincpu->set_addrmap(AS_PROGRAM, &viper_board::viper_serial_boards_map);

	MFIGHTC_CENTER(config, m_mfightc_center, XTAL(19'660'800));
	ns16550_device &chan1 = *this->template subdevice<ns16550_device>("duart_com:chan1");
	chan1.out_tx_callback().set(m_mfightc_center, FUNC(mfightc_center_device::rxd_w));
	m_mfightc_center->txd_handler().set(chan1, FUNC(ns16550_device::rx_w));
	m_mfightc_center->cts_handler().set(chan1, FUNC(ns16550_device::cts_w));
}

template <typename Base>
void viper_board<Base>::boxing_map(address_map &map)
{
	viper_serial_boards_map(map);
	map(0xffe28010, 0xffe28010).w(FUNC(viper_board::pad_adc_w));
	map(0xffe28018, 0xffe28018).r(FUNC(viper_board::pad_adc_r));
	map(0xffe20000, 0xffe20000).w(FUNC(viper_board::pad_drive_w));
}

// Boxing Mania: pad self test drive, two bits per punch pad (channel 4 + n in bits 2n,
// 2n + 1).  The calibration writes 0x5f and wants every pad to read low,
// then 0xf5 and wants each to read at least 60 higher: with bits 1 and 3
// inverted (the two sides seem wired the other way round), 11 pulls the
// pad's peak detector high, 01 low and 00 leaves it alone.
template <typename Base>
void viper_board<Base>::pad_drive_w(u8 data)
{
	m_pad_drive = data ^ 0x0a;
	m_pad_drive_raw = data; // Mocap Boxing: the glove multiplexer
}

template <typename Base>
void viper_board<Base>::pad_adc_w(u8 data)
{
	m_pad_adc->cs_write(BIT(data, 6));
	m_pad_adc->di_write(BIT(data, 5));
	m_pad_adc->clk_write(BIT(data, 7));
}

template <typename Base>
u8 viper_board<Base>::pad_adc_r()
{
	return m_pad_adc->do_read() << 7;
}

template <typename Base>
double viper_board<Base>::pad_adc_input(u8 input)
{
	// channels 4 to 7: the punch pads, a peak detector holding how hard
	// the pad was hit (0 at rest, up to 0xc0) that leaks away; 3: the head
	// pad, 0x80 at rest and lower when hit; 2: 0x80
	if (input == ADC083X_VREF)
		return 5.0;
	u32 const pads = m_pads.read_safe(0);
	double v = 0;
	switch (input)
	{
	case ADC083X_CH2: v = 0x80; break;
	case ADC083X_CH3: v = BIT(pads, 4) ? 0x20 : 0x80; break;
	case ADC083X_CH4: case ADC083X_CH5: case ADC083X_CH6: case ADC083X_CH7:
	{
		// leak with a 0.1 s time constant since the last conversion
		attotime const now = machine().time();
		double const decay = exp(-(now - m_pad_time).as_double() / 0.1);
		m_pad_time = now;
		for (auto &l : m_pad_level)
			l *= decay;

		static const u8 button[4] = { 1, 0, 3, 2 };
		for (int n = 0; n < 4; n++)
		{
			u8 const drive = (m_pad_drive >> (n * 2)) & 3;
			if (drive == 3 || BIT(pads, button[n]))
				m_pad_level[n] = 0xc0;
			else if (drive == 1)
				m_pad_level[n] = 0;
		}
		v = m_pad_level[input - ADC083X_CH4];
		break;
	}
	default: break;
	}
	return v * 5.0 / 255.0;
}

template <typename Base>
void viper_board<Base>::viper_boxing(machine_config &config)
{
	viper_fullbody(config);
	m_maincpu->set_addrmap(AS_PROGRAM, &viper_board::boxing_map);
	ADC0838(config, m_pad_adc);
	m_pad_adc->set_input_callback(FUNC(viper_board::pad_adc_input));
	P911_BODY_SENSOR(config, m_p911_body, XTAL(19'660'800));
	ns16550_device &chan1 = *this->template subdevice<ns16550_device>("duart_com:chan1");
	chan1.out_tx_callback().set(m_p911_body, FUNC(p911_body_sensor_device::rxd_w));
	m_p911_body->txd_handler().set(chan1, FUNC(ns16550_device::rx_w));
	chan1.out_rts_callback().set(m_p911_body, FUNC(p911_body_sensor_device::rts_w));
}

// one side of the cabinet: its IR gun board on UART B
template <typename Base>
void viper_board<Base>::viper_wcombat(machine_config &config)
{
	viper(config);
	m_maincpu->set_addrmap(AS_PROGRAM, &viper_board::wcombat_map);

	// UART B goes to the gun board, or on the right board of a linked
	// cabinet to the I/O board; the game picks them by the line rate
	WCOMBAT_GUN_BOARD(config, m_wcombat_gun, XTAL(19'660'800));
	WCOMBAT_IO_BOARD(config, m_wcombat_io, XTAL(19'660'800));
	ns16550_device &chan1 = *this->template subdevice<ns16550_device>("duart_com:chan1");
	input_merger_device &rxd(INPUT_MERGER_ALL_HIGH(config, "uartb_rxd"));
	rxd.output_handler().set(chan1, FUNC(ns16550_device::rx_w));
	chan1.out_tx_callback().set(m_wcombat_gun, FUNC(wcombat_gun_board_device::rxd_w));
	chan1.out_tx_callback().append(m_wcombat_io, FUNC(wcombat_io_board_device::rxd_w));
	m_wcombat_gun->txd_handler().set(rxd, FUNC(input_merger_device::in_w<0>));
	m_wcombat_io->txd_handler().set(rxd, FUNC(input_merger_device::in_w<1>));
	m_wcombat_gun->cts_handler().set(chan1, FUNC(ns16550_device::cts_w));
}

void viper_link_state::wcombat_link(machine_config &config)
{
	// the left board reads the rifles and buttons of all four players,
	// the right board talks to the I/O board
	VIPER_BOARD(config, m_board[0], &viper_board_device::viper_wcombat, &viper_board_device::init_vipercf,
			INPUT_PORTS_NAME(wcombat_link_left), ":rboard:lanc");
	VIPER_BOARD(config, m_board[1], &viper_board_device::viper_wcombat, &viper_board_device::init_vipercf,
			INPUT_PORTS_NAME(wcombat_link_right), ":lboard:lanc", ":lboard:IOB");

	config.set_default_layout(layout_wcombatl);
}

// the sequel keeps the boards and adds the security dongle
template <typename Base>
template <u8 Region>
void viper_board<Base>::viper_p9112(machine_config &config)
{
	viper_p911<Region>(config);
	DS2430A(config, m_ds2430_ext);
}

template <typename Base>
void viper_board<Base>::omz3d_map(address_map &map)
{
	map(0x00000, 0x0ffff).rom().region("ioboard", 0);
}

template <typename Base>
void viper_board<Base>::viper_omz(machine_config &config)
{
	viper(config);

	upd784031_device &omz3dcpu(UPD784031(config, "omz3dcpu", 12000000));
	omz3dcpu.set_addrmap(AS_PROGRAM, &viper_board::omz3d_map);
}

/*****************************************************************************/

template <typename Base>
void viper_board<Base>::init_viper()
{
//  m_maincpu->space(AS_PROGRAM).install_legacy_readwrite_handler( *ide, 0xff200000, 0xff207fff, FUNC(hdd_r), FUNC(hdd_w) ); //TODO
}

template <typename Base>
void viper_board<Base>::init_viperhd()
{
	init_viper();

	m_maincpu->space(AS_PROGRAM).install_readwrite_handler(0xff300000, 0xff300fff, read64s_delegate(*this, FUNC(viper_board::ata_r)), write64s_delegate(*this, FUNC(viper_board::ata_w)));
}

template <typename Base>
void viper_board<Base>::init_vipercf()
{
	init_viper();

	m_maincpu->space(AS_PROGRAM).install_readwrite_handler(0xff000000, 0xff000fff, read64s_delegate(*this, FUNC(viper_board::cf_card_data_r)), write64s_delegate(*this, FUNC(viper_board::cf_card_data_w)));
	m_maincpu->space(AS_PROGRAM).install_readwrite_handler(0xff200000, 0xff200fff, read64s_delegate(*this, FUNC(viper_board::cf_card_r)), write64s_delegate(*this, FUNC(viper_board::cf_card_w)));

	m_maincpu->space(AS_PROGRAM).install_readwrite_handler(0xff300000, 0xff300fff, read64s_delegate(*this, FUNC(viper_board::unk_serial_r)), write64s_delegate(*this, FUNC(viper_board::unk_serial_w)));
}

template <typename Base>
uint16_t viper_board<Base>::ppp_sensor_r(offs_t offset)
{
	switch(offset)
	{
		case 0x06: return m_io_ppp_sensors[0]->read();
		case 0x0e: return m_io_ppp_sensors[1]->read();
		case 0x16: return m_io_ppp_sensors[2]->read();
		case 0x1e: return m_io_ppp_sensors[3]->read();
	}

	return 0;
}

/*****************************************************************************/

#define ROM_LOAD_BIOS(bios,name,offset,length,hash) \
		ROMX_LOAD(name, offset, length, hash, ROM_BIOS(bios))

#define VIPER_BIOS \
	ROM_REGION64_BE(0x40000, "user1", 0)    /* Boot ROM */ \
	ROM_SYSTEM_BIOS(0, "bios0", "GM941B01 (01/15/01)") \
		ROM_LOAD_BIOS(0, "941b01.u25", 0x00000, 0x40000, CRC(233e5159) SHA1(66ff268d5bf78fbfa48cdc3e1b08f8956cfd6cfb)) \
	ROM_SYSTEM_BIOS(1, "bios1", "GM941A01 (03/10/00)") \
		ROM_LOAD_BIOS(1, "941a01.u25", 0x00000, 0x40000, CRC(df6f88d6) SHA1(2bc10e4fbec36573aa8b6878492d37665f074d87))

ROM_START(kviper)
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	// presumably doesn't belong here
	ROM_LOAD("ds2430.u3", 0x00, 0x28, CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
ROM_END


/* Viper games with hard disk */
ROM_START(ppp2nd)
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(ef0e7caa) SHA1(02fef7465445d33f0288c49a8998a2759ad70823))
	// byte 0x1e (0) JAA (1) AAA
	// byte 0x1f (1) rental

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "ppp2nd", 0, SHA1(b8b90483d515c83eac05ffa617af19612ea990b0))
ROM_END

ROM_START(ppp2nda)
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430-aaa.u3", 0x00, 0x28, BAD_DUMP CRC(76906d8f) SHA1(ceea4addc881975cfd6b8e2283b9aecb6080bd99))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "ppp2nd", 0, SHA1(b8b90483d515c83eac05ffa617af19612ea990b0))
ROM_END

/* Viper games with Compact Flash card */
ROM_START(boxingm) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a45jaa_nvram.u39", 0x00000, 0x2000, CRC(c24e29fc) SHA1(efb6ecaf25cbdf9d8dfcafa85e38a195fa5ff6c4))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a45a02", 0, SHA1(9af2481f53de705ae48fad08d8dd26553667c2d0) )
ROM_END

ROM_START(code1d) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* game-specific DS2430 on PCB */
	ROM_LOAD("ds2430_code1d2.u3", 0x00, 0x28, BAD_DUMP CRC(817e725f) SHA1(0c36ddf1e0c4dc6f6b46ec73d3e86eb58247fa42))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("m48t58_uad.u39", 0x00000, 0x2000, CRC(22ef677d) SHA1(10b1e68d409edeca5af70aff1146b7373eeb3864) )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "922d02", 0, SHA1(01f35e324c9e8567da0f51b3e68fff1562c32116) )
ROM_END

ROM_START(code1db) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* game-specific DS2430 on PCB */
	ROM_LOAD("ds2430_code1d.u3", 0x00, 0x28, BAD_DUMP CRC(fada04dd) SHA1(49bd4e87d48f0404a091a79354bbc09cde739f5c))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("m48t58_uab.u39", 0x00000, 0x2000, CRC(6059cdad) SHA1(67f9d9239c3e3ef8c967f26c45fa9201981ad848) )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "922b02", 0, SHA1(4d288b5dcfab3678af662783e7083a358eee99ce) )
ROM_END

ROM_START(gticlub2) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	// both with non-default settings (check sound options for instance)
	ROM_LOAD("nvram.u39", 0x00000, 0x2000, BAD_DUMP CRC(d0604e84) SHA1(18d1183f1331af3e655a56692eb7ab877b4bc239))
	ROM_LOAD("941jab_nvram.u39", 0x00000, 0x2000, BAD_DUMP CRC(6c4a852f) SHA1(2753dda42cdd81af22dc6780678f1ddeb3c62013))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "941b02", 0,  SHA1(943bc9b1ea7273a8382b94c8a75010dfe296df14) )
ROM_END

ROM_START(gticlub2ea) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, NO_DUMP )

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("941eaa_nvram.u39", 0x00000, 0x2000, BAD_DUMP CRC(5ee7004d) SHA1(92e0ce01049308f459985d466fbfcfac82f34a47))

	DISK_REGION( "ata:0:hdd" ) // 32 MB Memory Card labeled 941 EA A02
	DISK_IMAGE( "941a02", 0,  SHA1(dd180ad92dd344b38f160e31833077e342cee38d) ) // with ATA id included
ROM_END

/* This CF card has sticker B41C02 */
ROM_START(jpark3) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("b41ebc_nvram.u39", 0x00000, 0x2000, CRC(55d1681d) SHA1(26868cf0d14f23f06b81f2df0b4186924439bb43))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "b41c02", 0, SHA1(fb6b0b43a6f818041d644bcd711f6a727348d3aa) )
ROM_END

/* This CF card has sticker B41C02 */
ROM_START(jpark3u) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("b41 ua rtc.u39", 0x00000, 0x1ff8, CRC(75fdda39) SHA1(6292ce0d32afdf6bde33ac7f1f07655fa17282f6))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "b41c02", 0, SHA1(fb6b0b43a6f818041d644bcd711f6a727348d3aa) )
ROM_END

/* This CF card has sticker B33A02 */
ROM_START(mocapglf) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, CRC(4d9d7178) SHA1(97215aa13136c1393363a0ebd1e5b885ca602293))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("b33uaa_nvram.u39", 0x00000, 0x2000, CRC(5eece882) SHA1(945e5e9882bd16513a2947f6823b985d51501fad))

	ROM_REGION(0x10000, "ioboard", 0) // OMZ-3DCPU PCB
	ROM_LOAD("kzkn1.bin", 0x00000, 0x10000, CRC(b87780d8) SHA1(bae84785d218daa9666143f08e2632ca1b7a4f72))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "b33a02", 0, SHA1(819d8fac5d2411542c1b989105cffe38a5545fc2) )
ROM_END

ROM_START(mocapb) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a29aaa_nvram.u39", 0x000000, 0x2000, CRC(14b9fe68) SHA1(3c59e6df1bb46bc1835c13fd182b1bb092c08759)) //supposed to be aab version?

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a29b02", 0, SHA1(f0c04310caf2cca804fde20805eb30a44c5a6796) ) //missing bootloader
ROM_END

ROM_START(mocapbj) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a29jaa_nvram.u39", 0x000000, 0x2000, CRC(2f7cdf27) SHA1(0b69d8728be12909e235268268a312982f81d46a))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a29a02", 0, SHA1(00afad399737652b3e17257c70a19f62e37f3c97) )
ROM_END

ROM_START(p911) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00aae_nvram.u39", 0x000000, 0x2000, BAD_DUMP CRC(9ecd75a3) SHA1(f9db35b91d4ef7fd61f21382fc62a6428d0b0c52))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00uad02", 0, SHA1(6acb8dc41920e7025b87034a3a62b185ef0109d9) ) // Actually is AAE/KAE
ROM_END

ROM_START(p911k) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00kae_nvram.u39", 0x000000, 0x2000, BAD_DUMP CRC(157e0361) SHA1(a4e301f1c73d148b3c18c9c02b67692ffdd6a664))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00uad02", 0, SHA1(6acb8dc41920e7025b87034a3a62b185ef0109d9) ) // Actually is AAE/KAE
ROM_END

ROM_START(p911ac) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00aac_nvram.u39", 0x000000, 0x2000, BAD_DUMP CRC(d65742ce) SHA1(20055c0b701c62b0f01cfe619d07bd9532cc3b45))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00uac02", 0, SHA1(b268789416dbf8886118a634b911f0ee254970de) ) // a00uac02 and a00kac02 are the same image
ROM_END

ROM_START(p911kc) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00kac_nvram.u39", 0x000000, 0x2000,  CRC(8ddc921c) SHA1(901538da237679fc74966a301278b36d1335671f) )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00kac02", 0, SHA1(b268789416dbf8886118a634b911f0ee254970de) )
ROM_END

ROM_START(p911ud) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00uad_nvram.u39", 0x000000, 0x2000,  BAD_DUMP CRC(c4f44a70) SHA1(d7946606bf72ca7a6f391c4832205ae6fb1ebd95) )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00eaa02", 0, SHA1(81565a2dce2e2b0a7927078a784354948af1f87c) ) // Is actually UAD/EAD
ROM_END

ROM_START(p911ed) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00ead_nvram.u39", 0x000000, 0x2000,  BAD_DUMP CRC(0314fc96) SHA1(cbf421bb37f0a122944fbccf8f4c80380c89e094) )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00eaa02", 0, SHA1(81565a2dce2e2b0a7927078a784354948af1f87c) ) // Is actually UAD/EAD
ROM_END

ROM_START(p911j) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a00jaa_nvram.u39", 0x000000, 0x2000, CRC(9ecf70dc) SHA1(4769a99b0cc28563e219860b8d480f32d1e21f60))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a00jac02", 0, SHA1(d962d3a8ea84c380767d0fe336296911c289c224) )
ROM_END

ROM_START(p9112) /* dongle-protected version */
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430_ext", ROMREGION_ERASE00)       /* plug-in male DIN5 dongle containing a DS2430. The sticker on the dongle says 'GCB11-UA' */
	ROM_LOAD("ds2430_p9112.u3", 0x00, 0x28, CRC(d745c6ee) SHA1(065c9d0df1703b3bbb53a07f4923fdee3b16f80e))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("b11uad_nvram.u39", 0x000000, 0x2000, CRC(cda37033) SHA1(a94524824f21a0106928b4fe01d86f967bd5aa82))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "b11a02", 0, SHA1(57665664321b78c1913d01f0d2c0b8d3efd42e04) )
ROM_END

ROM_START(sscopex)
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, CRC(e4f44830) SHA1(97a43ae1605b59ffc57b59608f46e6258dcee5ba) )

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a13eaa_nvram.u39", 0x000000, 0x2000, CRC(7b0e1ac8) SHA1(1ea549964539e27f87370e9986bfa44eeed037cd))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a13c02", 0, SHA1(d740784fa51a3f43695ea95e23f92ef05f43284a) )
ROM_END

ROM_START(sscopexu)
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, CRC(427a65ef) SHA1(745e951715ece9f60898b7ed4809e69558145d2d))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a13uaa_nvram.u39", 0x000000, 0x2000, CRC(7b0e1ac8) SHA1(1ea549964539e27f87370e9986bfa44eeed037cd))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a13c02", 0, SHA1(d740784fa51a3f43695ea95e23f92ef05f43284a) )
ROM_END

//TODO: sscopexb + many nvram clone versions.

ROM_START(sogeki) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, CRC(771d8256) SHA1(afd89ae2d196fe40174bba46581d1eb5c2302932) )

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("nvram.u39", 0x000000, 0x2000, CRC(2f325c55) SHA1(0bc44f40f981a815c8ce64eae95ae55db510c565))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a13b02", 0, SHA1(c25a61b76d365794c2da4a9e7de88a5519e944ec) )
ROM_END

ROM_START(sscopefh)
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, CRC(9271c24f) SHA1(f194fea15969b322c96cce8f0335dccd3475a3e6) )

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("nvram.u39", 0x000000, 0x2000, CRC(2dd07bdf) SHA1(dadc189625e11c98f68afd988700a842c78b0ca7) )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "ccca02", 0, SHA1(ec0d9a1520f17c73750de71dba8b31bc8c9d0409) )
ROM_END

ROM_START(thrild2) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a41ebb_nvram.u39", 0x00000, 0x2000, CRC(22f59ac0) SHA1(e14ea2ba95b72edf0a3331ab82c192760bfdbce3))
//  a41eba_nvram == a41ebb_nvram

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a41b02", 0, SHA1(0426f4bb9001cf457f44e2c22e3d7575b8049aa3) )
ROM_END

ROM_START(thrild2j) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a41jaa_nvram.u39", 0x00000, 0x2000, CRC(d56226d5) SHA1(085f40816befde993069f56fdd5f8bd6ccfcf301))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a41a02", 0, SHA1(bbb71e23bddfa07dfa30b6565a35befd82b055b8) ) // same as Asian version
ROM_END

ROM_START(thrild2a) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a41aaa_nvram.u39", 0x00000, 0x2000, CRC(d5de9b8e) SHA1(768bcd46a6ad20948f60f5e0ecd2f7b9c2901061))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a41a02", 0, SHA1(bbb71e23bddfa07dfa30b6565a35befd82b055b8) )
ROM_END

ROM_START(thrild2c) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("941eaa_nvram.u39", 0x00000, 0x2000, NO_DUMP )

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a41c02", 0, BAD_DUMP SHA1(ab3020e8709768c0fd2467573e92b679a05944e5) )
ROM_END

ROM_START(tsurugi) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a30eab_nvram.u39", 0x00000, 0x2000, CRC(c123342c) SHA1(55416767608fe0311a362854a16b214b04435a31))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a30b02", 0, SHA1(d2be83b7323c365ba445de7697c3fb8eb83d0212) )
ROM_END

ROM_START(tsurugij) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("a30jac_nvram.u39", 0x00000, 0x2000, BAD_DUMP CRC(0e2c0e61) SHA1(d77670e214f618652e67fa91e644750894a0c5c7))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "a30c02", 0, SHA1(533b5669b00884a800df9ba29651777a76559862) )
ROM_END

/* This CF card has sticker C22D02 */
ROM_START(wcombat) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("wcombat_nvram.u39", 0x00000, 0x2000, CRC(4f8b5858) SHA1(68066241c6f9db7f45e55b3c5da101987f4ce53c))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "c22d02", 0, SHA1(69a24c9e36b073021d55bec27d89fcc0254a60cc) ) // chs 978,8,32
ROM_END

#define VIPER_BIOS_BOARD(board) \
	ROM_REGION64_BE(0x40000, board ":user1", 0) \
		ROM_LOAD_BIOS(0, "941b01.u25", 0x00000, 0x40000, CRC(233e5159) SHA1(66ff268d5bf78fbfa48cdc3e1b08f8956cfd6cfb)) \
		ROM_LOAD_BIOS(1, "941a01.u25", 0x00000, 0x40000, CRC(df6f88d6) SHA1(2bc10e4fbec36573aa8b6878492d37665f074d87))

#define WCOMBAT_BOARD(board) \
	VIPER_BIOS_BOARD(board) \
	ROM_REGION(0x28, board ":ds2430", ROMREGION_ERASE00) \
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105)) \
	ROM_REGION(0x2000, board ":m48t58", ROMREGION_ERASE00) \
	ROM_LOAD("wcombat_nvram.u39", 0x00000, 0x2000, CRC(4f8b5858) SHA1(68066241c6f9db7f45e55b3c5da101987f4ce53c)) \
	DISK_REGION( board ":ata:0:hdd" ) \
	DISK_IMAGE( "c22d02", 0, SHA1(69a24c9e36b073021d55bec27d89fcc0254a60cc) )

ROM_START(wcombatl)
	ROM_SYSTEM_BIOS(0, "bios0", "GM941B01 (01/15/01)")
	ROM_SYSTEM_BIOS(1, "bios1", "GM941A01 (03/10/00)")
	WCOMBAT_BOARD("lboard")
	WCOMBAT_BOARD("rboard")
ROM_END

ROM_START(wcombatk) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, NO_DUMP )

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("wcombatk_nvram.u39", 0x00000, 0x2000, CRC(ebd4d645) SHA1(2fa7e2c6b113214f3eb1900c8ceef4d5fcf0bb76))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "c22c02", 0, BAD_DUMP SHA1(8bd1dfbf926ad5b28fa7dafd7e31c475325ec569) )
ROM_END

ROM_START(wcombatu) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, NO_DUMP )

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("warzaid u39 c22d02", 0x00000, 0x2000, CRC(71744990) SHA1(19ed07572f183e7b3a712704ebddf7a848c48a78) )

	DISK_REGION( "ata:0:hdd" )
	// CHD image provided had evidence of being altered by Windows, probably was put in a Windows machine without write protection hardware (bad idea)
	// label was the same as this, so this should be a clean and correct version.
	DISK_IMAGE( "c22d02", 0, SHA1(69a24c9e36b073021d55bec27d89fcc0254a60cc) ) // chs 978,8,32
ROM_END

/* This CF card has sticker C22A02 */
ROM_START(wcombatj) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("wcombatj_nvram.u39", 0x00000, 0x2000, CRC(bd8a6640) SHA1(2d409197ef3fb07d984d27fa943f29c7a711d715))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "c22a02", 0, SHA1(7200c7c436491fd8027d6d7139a80ee3b984697b) ) // chs 978,8,32
ROM_END

ROM_START(xtrial) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("b4xjab_nvram.u39", 0x00000, 0x2000, CRC(33708a93) SHA1(715968e3c9c15edf628fa6ac655dc0864e336c6c))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "b4xb02", 0, SHA1(d8d54f3f16b762bf0187fe29b2f8696015c0a940) )
ROM_END

/* Viper Satellite Terminal games */

/*
Mahjong Fight Club (Konami Viper h/w)
Konami, 2002
78,8,3)
PCB number - GM941-PWB(A)C Copyright 1999 Konami Made In Japan

Mahjong Fight Club is a multi player Mahjong battle game for up to 8 players. A
single PCB will not boot unless all of the other units are connected and powered
on, although how exactly they're connected is unknown. There is probably a
master unit that talks to all of the 8 satellite units. At the moment I have
only 2 of the 8 satellite units so I can't confirm that.
However, I don't have access to the main unit anyway as it was not included in
the auction we won :(

The Viper hardware can accept additional PCBs inside the metal box depending on
the game. For Mahjong Fight Club, no additional PCBs are present or required.

The main CPU is a Motorola XPC8240LZU200E
The main graphics chip is heatsinked. It's a BGA chip, and might be something
like a Voodoo chip? Maybe :-)
There's 1 Konami chip stamped 056879
There's also a bunch of video RAMs and several PLCC FPGAs or CPLDs
There's also 1 PLCC44 chip stamped PC16552

Files
-----
c09jad04.bin is a 64M Compact Flash card. The image was simply copied from the
card as it is PC readable. The card contains only 1 file named c09jad04.bin

941b01.u25 is the BIOS, held in a 2MBit PLCC32 Fujitsu MBM29F002 EEPROM and
surface mounted at location U25. The BIOS is common to ALL Viper games.

nvram.u39 is a ST M48T58Y Timekeeper NVRAM soldered-in at location U39. The
codes at the start of the image (probably just the first 16 or 32 bytes) are
used as a simple (and very weak) protection check to stop game swaps. The
contents of the NVRAM is different for ALL games on this hardware.

Some games use a dongle and swapping games won't work unless the dongle is also provided.
The following games comes with a dongle....
Mahjong Fight Club

For non-dongled games, I have verified the following games will work when the
CF card and NVRAM are swapped....
*/

/* This CF card has sticker C09JAD04 */
ROM_START(mfightc) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("nvram.u39", 0x00000, 0x2000, CRC(9fb551a5) SHA1(a33d185e186d404c3bf62277d7e34e5ad0000b09)) //likely non-default settings
	ROM_LOAD("c09jad_nvram.u39", 0x00000, 0x2000, CRC(33e960b7) SHA1(a9a249e68c89b18d4685f1859fe35dc21df18e14))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "c09d04", 0, SHA1(7395b7a33e953f65827aea44461e49f8388464fb) )
ROM_END

/* This CF card has sticker C09JAC04 */
ROM_START(mfightcc) //*
	VIPER_BIOS

	ROM_REGION(0x28, "ds2430", ROMREGION_ERASE00)       /* DS2430 */
	ROM_LOAD("ds2430.u3", 0x00, 0x28, BAD_DUMP CRC(f1511505) SHA1(ed7cd9b2763b3e377df9663943160f9871f65105))

	ROM_REGION(0x2000, "m48t58", ROMREGION_ERASE00)     /* M48T58 Timekeeper NVRAM */
	ROM_LOAD("c09jac_nvram.u39", 0x00000, 0x2000, BAD_DUMP CRC(2d100e2b) SHA1(209764130ec3279fe17fe98de6cd0780b80c148f))

	DISK_REGION( "ata:0:hdd" )
	DISK_IMAGE( "c09c04", 0, SHA1(bf5f7447d74399d34edd4eb6dfcca7f6fc2154f2) )
ROM_END


} // anonymous namespace


/*****************************************************************************/

/* Viper BIOS */
GAME(1999, kviper,    0,         viper,     viper,      viper_state, init_viper,    ROT0,  "Konami", "Konami Viper BIOS", MACHINE_IS_BIOS_ROOT)

GAME(2001, ppp2nd,    kviper,    viper_ppp, ppp2nd,     viper_state, init_viperhd,  ROT0,  "Konami", "ParaParaParadise 2nd Mix (JAA)", MACHINE_NOT_WORKING)
GAME(2001, ppp2nda,   ppp2nd,    viper_ppp, ppp2nd,     viper_state, init_viperhd,  ROT0,  "Konami", "ParaParaParadise 2nd Mix (AAA)", MACHINE_NOT_WORKING)

GAME(2001, boxingm,   kviper,    viper_boxing, boxingm,    viper_state, init_vipercf,  ROT0,  "Konami", "Boxing Mania: Ashita no Joe (ver JAA)", MACHINE_NOT_WORKING)
GAME(2000, code1d,    kviper,    viper,     code1d,     viper_state, init_vipercf,  ROT0,  "Konami", "Code One Dispatch Ver 1.21 (ver UAD)", MACHINE_NOT_WORKING)
GAME(2000, code1db,   code1d,    viper,     code1d,     viper_state, init_vipercf,  ROT0,  "Konami", "Code One Dispatch Ver 1.16 (ver UAB)", MACHINE_NOT_WORKING)
GAME(2000, gticlub2,  kviper,    viper,     gticlub2,   viper_state, init_vipercf,  ROT0,  "Konami", "GTI Club: Corso Italiano (ver JAB)", MACHINE_NOT_WORKING)
GAME(2000, gticlub2ea,gticlub2,  viper,     gticlub2ea, viper_state, init_vipercf,  ROT0,  "Konami", "Driving Party: Racing in Italy (ver EAA)", MACHINE_NOT_WORKING)
GAME(2001, jpark3,    kviper,    viper,     jpark3,     viper_state, init_vipercf,  ROT0,  "Konami", "Jurassic Park III (ver EBC)", MACHINE_NOT_WORKING)
GAME(2001, jpark3u,   jpark3,    viper,     jpark3,     viper_state, init_vipercf,  ROT0,  "Konami", "Jurassic Park III (ver UBC)", MACHINE_NOT_WORKING)
GAME(2001, mocapglf,  kviper,    viper_omz, mocapglf,   viper_subscreen_state, init_vipercf,  ROT90, "Konami", "Mocap Golf (ver EAA:B)", MACHINE_NOT_WORKING)
GAME(2001, mocapb,    kviper,    viper_boxing, mocapb,     viper_state, init_vipercf,  ROT90, "Konami", "Mocap Boxing (ver AAB)", MACHINE_NOT_WORKING)
GAME(2001, mocapbj,   mocapb,    viper_boxing,   mocapb,     viper_state, init_vipercf,  ROT90, "Konami", "Mocap Boxing (ver JAA)", MACHINE_NOT_WORKING)
GAME(2000, p911,      kviper,    viper_p911<3>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "The Keisatsukan: Shinjuku 24-ji (ver AAE)", MACHINE_NOT_WORKING)
GAME(2000, p911k,     p911,      viper_p911<4>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "The Keisatsukan: Shinjuku 24-ji (ver KAE)", MACHINE_NOT_WORKING)
GAME(2000, p911ac,    p911,      viper_p911<3>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "The Keisatsukan: Shinjuku 24-ji (ver AAC)", MACHINE_NOT_WORKING)
GAME(2000, p911kc,    p911,      viper_p911<4>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "The Keisatsukan: Shinjuku 24-ji (ver KAC)", MACHINE_NOT_WORKING)
GAME(2000, p911ud,    p911,      viper_p911<1>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "Police 911 (ver UAD)", MACHINE_NOT_WORKING)
GAME(2000, p911ed,    p911,      viper_p911<2>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "Police 24/7 (ver EAD)", MACHINE_NOT_WORKING)
GAME(2000, p911j,     p911,      viper_p911<0>,     p911,       viper_state, init_vipercf,  ROT90, "Konami", "The Keisatsukan: Shinjuku 24-ji (ver JAE)", MACHINE_NOT_WORKING)
GAME(2001, p9112,     kviper,    viper_p9112<1>,     p9112,      viper_state, init_vipercf,  ROT90, "Konami", "Police 911 2 (VER. UAA:B)", MACHINE_NOT_WORKING)
GAME(2001, sscopex,   kviper,    viper,     sscopex,    viper_subscreen_state, init_vipercf,  ROT0,  "Konami", "Silent Scope EX (ver EAC 1.20)", MACHINE_NOT_WORKING)
GAME(2001, sscopexu,  sscopex,   viper,     sscopex,    viper_subscreen_state, init_vipercf,  ROT0,  "Konami", "Silent Scope EX (ver UAC 1.20)", MACHINE_NOT_WORKING)
GAME(2001, sogeki,    sscopex,   viper,     sogeki,     viper_subscreen_state, init_vipercf,  ROT0,  "Konami", "Sogeki (ver JRB 1.01)", MACHINE_NOT_WORKING)
GAME(2002, sscopefh,  kviper,    viper,     sscopefh,   viper_subscreen_state, init_vipercf,  ROT0,  "Konami", "Silent Scope Fortune Hunter (ver EAA)", MACHINE_NOT_WORKING) // UK only?
GAME(2001, thrild2,   kviper,    viper,     thrild2,    viper_state, init_vipercf,  ROT0,  "Konami", "Thrill Drive 2 (ver EBB)", MACHINE_NOT_WORKING)
GAME(2001, thrild2j,  thrild2,   viper,     gticlub2,   viper_state, init_vipercf,  ROT0,  "Konami", "Thrill Drive 2 (ver JAA)", MACHINE_NOT_WORKING)
GAME(2001, thrild2a,  thrild2,   viper,     gticlub2,   viper_state, init_vipercf,  ROT0,  "Konami", "Thrill Drive 2 (ver AAA)", MACHINE_NOT_WORKING)
GAME(2001, thrild2c,  thrild2,   viper,     thrild2,    viper_state, init_vipercf,  ROT0,  "Konami", "Thrill Drive 2 (ver EAA)", MACHINE_NOT_WORKING)
GAME(2002, tsurugi,   kviper,    viper,     tsurugi,    viper_state, init_vipercf,  ROT0,  "Konami", "Tsurugi (ver EAB)", MACHINE_NOT_WORKING)
GAME(2002, tsurugij,  tsurugi,   viper,     tsurugi,    viper_state, init_vipercf,  ROT0,  "Konami", "Tsurugi (ver JAC)", MACHINE_NOT_WORKING)
GAME(2002, wcombat,   kviper,    viper_wcombat, wcombat4p,  viper_state, init_vipercf,  ROT0,  "Konami", "World Combat (ver AAD:B)", MACHINE_NOT_WORKING)
GAME(2002, wcombatk,  wcombat,   viper_wcombat, wcombat4p,  viper_state, init_vipercf,  ROT0,  "Konami", "World Combat (ver KBC:B)", MACHINE_NOT_WORKING)
GAME(2002, wcombatu,  wcombat,   viper,     wcombat2p,  viper_state, init_vipercf,  ROT0,  "Konami", "World Combat / Warzaid (ver UCD:B)", MACHINE_NOT_WORKING)
GAME(2002, wcombatl,  wcombat,   wcombat_link, wcombat_link, viper_link_state, empty_init, ROT0, "Konami", "World Combat (ver AAD:B, linked 4 players cabinet)", MACHINE_NOT_WORKING)
GAME(2002, wcombatj,  wcombat,   viper_wcombat, wcombat4p,  viper_state, init_vipercf,  ROT0,  "Konami", "World Combat (ver JAA)", MACHINE_NOT_WORKING)
GAME(2002, xtrial,    kviper,    viper,     xtrial,     viper_state, init_vipercf,  ROT0,  "Konami", "Xtrial Racing (ver JAB)", MACHINE_NOT_WORKING)

GAME(2002, mfightc,   kviper,    viper_mfightc, mfightc,   viper_state, init_vipercf,  ROT0,  "Konami", "Mahjong Fight Club (ver JAD)", MACHINE_NOT_WORKING)
GAME(2002, mfightcc,  mfightc,   viper_mfightc, mfightc,   viper_state, init_vipercf,  ROT0,  "Konami", "Mahjong Fight Club (ver JAC)", MACHINE_NOT_WORKING)
