// LibriVox audiobooks + Project Gutenberg texts: search, download, play/read.
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <vector>
bool handleBooksApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
String booksStatus();
bool booksBusy();
// on-screen search: kind 0 LibriVox, 1 Gutenberg; results filled by a task
void booksSearchStart(int kind, const String& q);
int booksSearchCount();
bool booksSearchResult(int i, String& id, String& title, String& author, String& extra);
bool booksDownloadStart(int kind, const String& id);
// Read aloud (touch reader and the /read web page): Google Translate's public translate_tts
// returns MP3 for up to ~200 characters; tl picks the accent (en, en-GB, en-AU, en-IN), no speed control.
struct TtsSpan { uint32_t s, e; };                 // byte range in the book of one spoken piece
String ttsAccent();                                // NVS shelfui/ttsacc, default "en"
// Split raw text (which starts at byte 'base' of the book) into pieces of up to ~170 spoken
// characters, cut after a sentence where there is one, else at a space. Appends one URL and one
// span per piece; returns how many raw bytes were used (less than raw.length() at maxPieces).
size_t ttsBuild(const String& raw, uint32_t base, std::vector<String>& urls, std::vector<TtsSpan>& spans, size_t maxPieces = 40);
// NVS key (namespace "reader") for a book's saved position: kind 'o' = page offset, 'a' = read-aloud offset.
String readerPosKey(char kind, const String& path);
bool handleWebMediaApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);   // p4_webmedia.cpp: /radio, /read
#endif
