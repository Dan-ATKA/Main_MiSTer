// udp_harness.cpp — runs the real support/netplay/netplay.cpp (thread, UDP,
// ini parsing, ROM reload handshake) on x86 against a FakeFpga, with the few
// MiSTer functions it calls stubbed out. One process per player:
//
//   udp_harness <host|join> <workdir> <frames>
//
// Prints "RESULT frames=<n> digest=<hash of every input seen>" on success.
// run_udp_test.sh starts a host and a join and compares the digests.

#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <string>

#include "../netplay.h"
#include "fake_fpga.h"

using namespace netplay;

static FakeFpga   *fpga;
static std::string workdir;
static int         reloads = 0;

// --- stubs for the MiSTer functions netplay.cpp uses ------------------------

char *user_io_get_core_name(int) { static char n[] = "NES"; return n; }
char *user_io_get_core_path(const char *, int) { static char p[] = "games/NES"; return p; }

// The RAM folder for server games is a plain folder here (no root needed).
extern "C" int mount(const char *, const char *, const char *, unsigned long, const void *) { return 0; }
extern "C" int umount2(const char *, int) { return 0; }

char *user_io_get_confstr(int index)
{
	static char a[] = "NES", b[] = "V,v261030";
	return index == 0 ? a : index == 1 ? b : nullptr;
}

static uint32_t osd_netplay = 0;            // [89:88]: 0 = netplay.ini, 2 Host, 3 Join

uint32_t user_io_status_get(const char *opt, int)
{
	if (!strcmp(opt, "[89:88]")) return osd_netplay;
	if (!strcmp(opt, "[66:65]")) return 1;   // RAM Clear $00
	if (!strcmp(opt, "[20]")) return 1;      // cheats off
	return 0;
}

int user_io_file_tx(const char *name, unsigned char index, char opensave, char, char, uint32_t)
{
	reloads++;
	printf("[harness] reload %s index %u opensave %d\n", name, index, opensave);
	if (!opensave) { printf("[harness] reload without opensave: .sav would not load\n"); reloads += 100; }
	netplay_note_file(name, index, opensave);   // like the real one: must be ignored
	return 1;
}

const char *getFullPath(const char *name)
{
	static char buf[1024];
	snprintf(buf, sizeof(buf), "%s/%s", workdir.c_str(), name);
	return buf;
}

void Info(const char *message, int, int, int, int) { printf("[osd] %s\n", message); fflush(stdout); }

void *shmem_map(uint32_t, uint32_t) { return fpga->own; }
int shmem_unmap(void *, uint32_t) { return 1; }

// -----------------------------------------------------------------------------

static uint64_t now_ms()
{
	timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void make_rom(const char *path)            // same bytes on both sides
{
	FILE *f = fopen(path, "wb");
	uint8_t hdr[16] = {'N', 'E', 'S', 0x1A, 2, 1};
	fwrite(hdr, 16, 1, f);
	for (int i = 0; i < 40960; i++) fputc((i * 7) & 0xFF, f);
	fclose(f);
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "makerom")) { make_rom(argv[2]); return 0; }
	if (argc != 4) { fprintf(stderr, "usage: udp_harness <host|join> <workdir> <frames>\n"); return 2; }
	bool host = !strcmp(argv[1], "host");
	workdir = argv[2];
	// NP_OSD=1: netplay.ini says mode=off, the OSD "Netplay" option picks host/join
	bool osd = getenv("NP_OSD") != nullptr;
	if (osd) osd_netplay = host ? 2 : 3;
	uint32_t want = (uint32_t)atoi(argv[3]);

	// NP_SERVER=host:port key: both sides meet in a room on a netplay-server and
	// load the game it hands out (into games/NES/_Netplay server)
	const char *server = getenv("NP_SERVER");
	const char *key = getenv("NP_KEY");
	FILE *f = fopen(getFullPath("netplay.ini"), "w");
	fprintf(f, "; test\n[netplay]\nmode = %s ; comment\npeer=%s\nport=47845\ndelay=3\n",
	        osd ? "off" : host ? "host" : "join", host || server ? "" : "127.0.0.1");
	if (server) fprintf(f, "server=%s\nroom=test room\nkey=%s\n", server, key ? key : "");
	fclose(f);

	const char *game = "game.nes";
	if (server)
	{
		std::string d = getFullPath("games");
		mkdir(d.c_str(), 0755);
		d += "/NES";
		mkdir(d.c_str(), 0755);
		game = "games/NES/_Netplay server/game.nes";
	}
	else make_rom(getFullPath(game));

	fpga = new FakeFpga(host ? 0 : 1);
	netplay_start();
	if (server)                                // wait for the download
	{
		uint64_t t = now_ms();
		struct stat st;
		while (stat(getFullPath(game), &st) && now_ms() - t < 10000) { netplay_poll(); usleep(10000); }
		if (stat(getFullPath(game), &st)) { printf("[harness] no game from the server\n"); return 1; }
		netplay_poll();
	}
	netplay_note_file("palette.pal", 3, 0);    // a custom palette must not start a session
	netplay_note_file(game, 1, 1);

	uint64_t t0 = now_ms();
	while (fpga->frame < want && now_ms() - t0 < 60000)
	{
		fpga->step(now_ms());
		netplay_poll();
		usleep(500);
	}
	// Keep going a moment: stopping sends BYE, and the other side may still be
	// a frame or two short of the target.
	uint32_t reached = fpga->frame;
	for (uint64_t t = now_ms(); now_ms() - t < 500; usleep(500)) { fpga->step(now_ms()); netplay_poll(); }
	netplay_stop();

	uint64_t digest = 1469598103934665603ULL;
	uint32_t n = 0;
	for (auto &p : fpga->seen)
	{
		if (n++ >= want) break;                // the same frames on both sides
		digest = (digest ^ p.first) * 1099511628211ULL;
		digest = (digest ^ p.second) * 1099511628211ULL;
	}
	printf("RESULT frames=%u stalls=%u reloads=%d digest=%016llx\n", reached, fpga->stalls, reloads, (unsigned long long)digest);
	return (reached >= want && reloads == 1) ? 0 : 1;
}
