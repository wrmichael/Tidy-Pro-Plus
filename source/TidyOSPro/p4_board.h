// TidyOS Pro - Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: the board's own screen, touch, USB keyboard + mouse
// and speaker (p4_board.cpp). Only built for the ESP32-P4 (-DTIDYOS_P4).
//
//   screen    7" IPS, 1024 x 600, EK79007 over 2-lane MIPI-DSI. The 640 x 480 desktop is drawn scaled to
//             800 x 600 in the middle (the same picture the browser gets). It uses the monitor hooks the XIAO's
//             VGA output uses (vgaS3SetOn / vgaS3Palette / vgaS3Mouse in core.h), so the rest of TidyOS
//             treats it like that monitor.
//   touch     GT911 (5 points) on I2C (SDA 7, SCL 8): a tap is a left click, a drag drags, two fingers
//             are a right click.
//   USB       keyboards and mice on the two USB-A ports (USB 2.0 host, through the board's hub).
//   speaker   ES8311 codec + amplifier (I2S MCLK 13, BCLK 12, LRCK 10, DOUT 9; amplifier on GPIO 53).
//             A small MIDI synthesiser plays songs built into the firmware (midi_songs.h) or .mid files.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string>

void p4BoardBegin();                 // touch, USB host and the speaker (the screen starts with vgaS3SetOn)

// screen
bool p4ScreenOk();                   // the panel answered and is showing the desktop
void p4Backlight(int pct);           // 0..100
int  p4BacklightPct();
int  p4ScreenFit();                  // 0 sharp (640x480, centred), 1 stretched to 800x600, smoothed
void p4SetScreenFit(int fit);

// input
bool p4TouchOk();
void p4TouchCalibrate();             // the 3-target touch setup on the screen (runs by itself the first time)
int  p4UsbKeyboards();
void p4KbdFocus(uintptr_t id, bool text, int y1, int y2);   // (the desktop, every 100 ms) the focused window, and if it
                                                              // takes typing, where it is: the on-screen keyboard follows
bool p4KbdShowing();
int  p4UsbMice();

// speaker + MIDI
bool p4AudioOk();
bool p4PlayMidi(const uint8_t * data, size_t len, const char * title, bool copy = false);   // starts it playing
bool p4PlayMidiFile(const std::string & path);
void p4PlayTestTone();               // a short rising chime
void p4Stop();
bool p4Playing();
void p4SetVolume(int pct);           // 0..100 (kept in the settings)
int  p4Volume();
void p4SongTime(uint32_t & posMs, uint32_t & lenMs);
std::string p4SongTitle();
std::string p4AudioStatus();
