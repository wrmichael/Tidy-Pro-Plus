// LibriVox audiobooks + Project Gutenberg texts: search, download, play/read.
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
#include <ESPAsyncWebServer.h>
bool handleBooksApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
String booksStatus();
bool booksBusy();
// on-screen search: kind 0 LibriVox, 1 Gutenberg; results filled by a task
void booksSearchStart(int kind, const String& q);
int booksSearchCount();
bool booksSearchResult(int i, String& id, String& title, String& author, String& extra);
bool booksDownloadStart(int kind, const String& id);
#endif
