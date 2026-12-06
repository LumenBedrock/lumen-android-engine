// HookManager (needs bionic linker internals) behind plain C functions for host_api.cpp
#include <mcpelauncher/hook.h>
extern "C" void* lumen_hook_create(void* lib, const char* sym, void* repl, void** orig) { return HookManager::instance.createHook(lib, sym, repl, orig); }
extern "C" void lumen_hook_delete(void* h) { HookManager::instance.deleteHook((HookManager::HookInstance*)h); }
extern "C" void lumen_hook_add_library(void* lib) { HookManager::instance.addLibrary(lib); }
extern "C" void lumen_hook_remove_library(void* lib) { HookManager::instance.removeLibrary(lib); }
extern "C" void lumen_hook_apply() { HookManager::instance.applyHooks(); }
