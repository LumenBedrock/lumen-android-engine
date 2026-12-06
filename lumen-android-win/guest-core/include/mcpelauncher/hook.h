#pragma once
// liblumen-core.so's mcpelauncher/hook.h (shadows mcpelauncher-core/include/mcpelauncher/hook.h): the same
// public HookManager calls, implemented by the host (api->hook_*), because hooks edit linker state.
// The symbol-index createHook overload is left out: nothing in the core uses it.

#include <string>

class HookManager {
public:
    struct HookInstance; // owned by the host

    static HookManager instance;

    void addLibrary(void* handle);

    void removeLibrary(void* handle);

    // NULL where the Linux HookManager throws (library not registered, no such symbol)
    HookInstance* createHook(void* lib, const char* symbolName, void* replacement, void** orig);

    void deleteHook(HookInstance* hook);

    void applyHooks();

    static std::string translateConstructorName(const char *name);
};
