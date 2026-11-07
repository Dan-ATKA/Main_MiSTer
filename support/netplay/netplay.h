// netplay.h — NES, SNES and Game Boy 2P lockstep netplay, Main_MiSTer integration (SPEC.md 7, 10, 11)

#ifndef NETPLAY_H
#define NETPLAY_H

void netplay_start(void);                                // a core was loaded; arms only for NES, SNES, GAMEBOY2P
void netplay_stop(void);                                 // core is about to change
void netplay_poll(void);                                 // main loop
void netplay_note_file(const char *name, unsigned char index, char opensave);   // from user_io_file_tx

#endif
