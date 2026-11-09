// netplay.h — NES, SNES, Game Boy 2P and arcade lockstep netplay, Main_MiSTer integration (SPEC.md 7, 10, 11, 12)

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

#endif
