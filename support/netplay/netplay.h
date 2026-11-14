// netplay.h — NES, SNES, Game Boy 2P, arcade and Neo Geo lockstep netplay, Main_MiSTer integration (SPEC.md 7, 10, 11, 12, 14)

#ifndef NETPLAY_H
#define NETPLAY_H

void netplay_start(void);                                // a core was loaded; arms only for NES, SNES, GAMEBOY2P, arcade with netplay
void netplay_stop(void);                                 // core is about to change
void netplay_poll(void);                                 // main loop
void netplay_note_file(const char *name, unsigned char index, char opensave);   // from user_io_file_tx
void netplay_note_arcade_rom(int index, const unsigned char *md5);   // mra_loader: a ROM index assembled
void netplay_note_arcade(const char *xml, int nvram);    // mra_loader: the MRA is loaded (ROMs and DIP switches sent)
void netplay_note_dip(void);                             // mra_loader: DIP switches sent
// Arcade, OSD "Join room" (jtframe F9, SPEC.md 12.5): the folder to browse
// ("" when there is none: a message says why), nullptr for any other entry
const char *netplay_rooms_dir(unsigned char index);
bool netplay_take_file(const char *name, unsigned char index);   // user_io_file_tx: true = a room was picked, nothing goes to the core
// Neo Geo (SPEC.md 14.2), from neogeo_romset_tx: before (true = the core is being
// loaded again for a fresh session, do not load) and after a ROM set loads (with
// the cart's configuration word); in between each piece of ROM as it goes to the
// core (index, offset in the index, data): the program and M1 make its identity
#include <stdint.h>
bool netplay_neogeo_before(const char *name, int cd_en);
void netplay_neogeo_data(int index, uint32_t offset, const uint8_t *data, uint32_t len);
void netplay_neogeo_loaded(const char *name, int cd_en, uint32_t config);

#endif
