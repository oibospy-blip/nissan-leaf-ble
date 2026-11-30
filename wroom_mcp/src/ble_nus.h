#pragma once
#include <Arduino.h>

typedef void (*BleCommandHandler)(const char *line);

void bleBegin(const char *name);
void bleEnsureAdvertising();
void bleSetCommandHandler(BleCommandHandler fn);
void bleNotifyLine(const char *line);
bool bleConnected();
