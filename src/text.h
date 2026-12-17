// The program's language: Italian on an Italian system, English everywhere else.
#pragma once
void text_init(const char *forced = nullptr); // "it" or "en"; otherwise the system decides
const char *tr(const char *english);           // the English text is the key
