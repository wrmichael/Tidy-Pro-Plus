// Windows share (SMB) source for The Shelf. See smb_shelf.cpp.
#pragma once
#include "shelf.h"

bool handleSmbApi(AsyncWebServerRequest* r, const String& url, WebRequestMethod m);
