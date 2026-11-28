#pragma once
#include <Arduino.h>

void bleBegin(const char *name);
void bleNotifyLine(const char *line);
bool bleConnected();
