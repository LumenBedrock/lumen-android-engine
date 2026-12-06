#pragma once
#include <lumen_host_api.h>

// the host's table, set first thing in lumen_core_main
extern const LumenHostApi* lumen_api;

// mcpelauncher_host_dlopen/_dlsym/_dlclose of the mod API (host_libs.cpp)
void* lumen_host_dlopen(const char* name, int flags);
void* lumen_host_dlsym(void* handle, const char* name);
int lumen_host_dlclose(void* handle);
