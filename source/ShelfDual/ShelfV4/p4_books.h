// LibriVox audiobooks + Project Gutenberg texts: search, download, play/read.
#pragma once
#if defined(SHELF_P4)
#include <Arduino.h>
#include <ESPAsyncWebServer.h>
bool handleBooksApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
String booksStatus();
#endif
