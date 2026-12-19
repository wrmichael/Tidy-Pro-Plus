// TidyOS input: Bluetooth LE keyboard + mouse host, key repeat, serial keyboard
#pragma once
#include <string>
#include "fabgl.h"
#include "fabui.h"

struct FoundDev {
  std::string name;
  std::string addr;
  bool isKbd;
  bool isMouse;
  bool bonded;
};

bool inputBluetoothOn();                 // running now (XIAO: its start-up switch)
void inputBegin();                       // call before the display grabs RAM
void inputAttach(fabgl::uiApp * app, fabgl::Keyboard * kbd, fabgl::BitmappedDisplayController * dc);
void inputStartPairScan(int seconds);    // look for new keyboards / mice
bool inputScanning();
int  inputFoundCount();
bool inputGetFound(int i, FoundDev & out);
void inputPair(int i);                   // connect + pair found device i (async)
void inputForgetAll();
int  inputKeyboards();
int  inputMice();
std::string inputStatus();               // short human readable status
// start-up switches window (before the desktop exists): browser clicks and keys go here
void inputBootGrab(bool on);
bool inputBootClick(int & x, int & y);   // true once per click
int  inputBootKey();                     // HID usage of a pressed key, or -1
// keyboard + mouse from the browser (HTML5), and on the ESP32-P4 from USB and the touch screen
void inputWebKey(uint8_t usage, uint8_t mods, bool down);        // HID usage + modifier bits
void inputWebMouse(int x, int y, int wheel, uint8_t buttons);   // absolute, screen pixels
void inputRelMouse(int dx, int dy, int wheel, uint8_t buttons); // relative (USB mice)
