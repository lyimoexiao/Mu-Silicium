#pragma once

#include <windows.h>

BOOL CheckRegistry(PCWSTR base);
BOOL StartBridge(PCWSTR device);
void StopBridge(void);
