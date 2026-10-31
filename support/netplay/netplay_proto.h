// netplay_proto.h — NES netplay: wire format and mailbox layout (SPEC.md 4, 7)
//
// Pure data handling with no I/O, so it builds and is unit tested on x86.

#ifndef NETPLAY_PROTO_H
#define NETPLAY_PROTO_H

#include <stdint.h>
#include <stddef.h>

namespace netplay {

// ---------------------------------------------------------------------------
// DDR3 mailbox, shared with rtl/netplay.sv

constexpr uint32_t MB_PHYS       = 0x3C000000;
constexpr uint32_t MB_SIZE       = 0x4000;

constexpr uint32_t MB_MAGIC      = 0x0000;
constexpr uint32_t MB_STATUS     = 0x0008;
constexpr uint32_t MB_CTRL       = 0x0010;
constexpr uint32_t MB_LOCAL      = 0x1000;
constexpr uint32_t MB_CRC        = 0x1800;
constexpr uint32_t MB_INPUT      = 0x2000;
constexpr uint32_t MB_RING       = 256;

constexpr uint64_t MAGIC_VALUE   = 0x313030504E53454EULL;   // "NESNP001"

enum FpgaState : uint8_t { FS_IDLE = 0, FS_ARMED = 1, FS_PRIME = 2, FS_RUN = 3, FS_ERROR = 4 };
enum FpgaError : uint8_t { FE_UNDERRUN = 1, FE_CTRL_DROP = 2, FE_RELOAD = 4 };

struct Status
{
	uint32_t frame;
	uint8_t  state;
	uint8_t  error;
	uint16_t stalls;
};

inline uint32_t ring_off(uint32_t base, uint32_t frame) { return base + (frame & (MB_RING - 1)) * 8; }

// CTRL is only believed by the FPGA with CTRL_MAGIC in its upper half: DDR3
// is not cleared between cores, and a stray word must never arm netplay.
constexpr uint32_t CTRL_MAGIC    = 0x4C525443;   // "CTRL"

inline uint64_t ctrl_word(bool enable, bool run, uint8_t session)
{
	if (!enable) return 0;
	return (uint64_t)CTRL_MAGIC << 32 | (uint64_t)session << 8 | (run ? 2u : 0u) | 1u;
}

// INPUT[f]: both 32-bit halves carry the frame tag and session, so a torn
// 64-bit store is never mistaken for a valid entry.
inline uint64_t input_word(uint32_t frame, uint8_t session, uint8_t p1, uint8_t p2)
{
	uint32_t tag = (uint32_t)(frame & 0xFFFF) << 16 | (uint32_t)session << 8;
	return (uint64_t)(tag | p2) << 32 | (tag | p1);
}

// Words that can never decode as valid: tags in the two halves differ.
constexpr uint64_t INVALID_WORD  = 0xFFFF000000000000ULL;

bool decode_local(uint64_t w, uint32_t frame, uint8_t session, uint8_t *joy);
bool decode_crc(uint64_t w, uint32_t frame, uint32_t *crc);
Status decode_status(uint64_t w);

// ---------------------------------------------------------------------------
// OSD settings that change emulation, packed for the handshake (SPEC.md 8)

struct Settings
{
	uint8_t sys_type;      // status [72:70]
	uint8_t ram_clear;     // status [66:65]
	uint8_t ppu_reset;     // status [64]
	uint8_t extra_spr;     // status [25]
	uint8_t mask_edges;    // status [28:27]
	uint8_t overscan;      // status [68:67]
	uint8_t cheats_off;    // status [20], 1 = off. Not checked: the core forces cheats off while netplay is active,
	                       // and the option is hidden (left at On) when the game has no cheat file
	uint8_t debug_dots;    // status [69], changes the picture
};

uint32_t pack_settings(const Settings &s);

// Why a session cannot start, or 0 if it can. Same codes go into HELLO_ACK.
enum Reject : uint8_t
{
	REJ_OK = 0,
	REJ_PROTOCOL,      // different protocol version
	REJ_CORE,          // different core build
	REJ_ROM,           // different ROM
	REJ_SAV,           // different battery save
	REJ_SETTINGS,      // different OSD settings
	REJ_RAM_CLEAR,     // RAM Clear must be $00 or $FF
	REJ_CHEATS,        // no longer sent (kept so the values stay the same)
	REJ_SYSTEM,        // Dendy, Vs. System, FDS and NSF are not supported in v1
	REJ_DELAY,         // delay outside 2..15
	REJ_BUSY,          // host already has a peer
};

const char *reject_text(uint8_t r);

// Checks one side can take part at all (independent of the peer).
uint8_t check_local(const Settings &s, uint8_t rom_region, uint8_t delay);

// rom_region from the iNES header: 0 NTSC, 1 PAL, 2 Dendy/multi, 3 Vs. or not iNES.
uint8_t rom_region_from_header(const uint8_t *hdr, size_t len, const char *ext);

// Recording file for record/replay: the ini's file= if set, otherwise one file
// per game, "netplay/<ROM file name>.npr" (relative to /media/fat).
void recording_path(char *out, size_t cap, const char *file, const char *rom);

// ---------------------------------------------------------------------------
// UDP packets (all little endian)

constexpr uint32_t PKT_MAGIC     = 0x31504E4E;   // "NNP1"
constexpr uint8_t  PROTO_VERSION = 1;
constexpr int      MAX_HISTORY   = 16;            // inputs per INPUT packet
constexpr int      MAX_PACKET    = 128;

enum PacketType : uint8_t { P_HELLO = 1, P_HELLO_ACK = 2, P_START = 3, P_INPUT = 4, P_CRC = 5, P_BYE = 6 };

struct Hello
{
	uint8_t  version;
	uint8_t  core_build[16];
	uint8_t  rom_md5[16];
	uint8_t  sav_md5[16];
	uint32_t settings;
	uint8_t  delay;
	uint8_t  accept;       // ACK only
	uint8_t  reason;       // ACK only
};

struct InputRun
{
	uint32_t first_frame;
	uint8_t  count;
	uint8_t  joy[MAX_HISTORY];
};

struct CrcReport
{
	uint32_t frame;
	uint32_t crc;
};

struct Packet
{
	uint8_t type;
	uint8_t session;
	union
	{
		Hello     hello;      // HELLO, HELLO_ACK
		InputRun  input;      // INPUT
		CrcReport crc;        // CRC
		uint8_t   reason;     // BYE
	};
};

// Returns the encoded length, or 0 if the packet does not fit.
size_t encode(const Packet &p, uint8_t *buf, size_t cap);

// Returns false for anything malformed; never reads past len.
bool decode(const uint8_t *buf, size_t len, Packet *p);

} // namespace netplay

#endif
