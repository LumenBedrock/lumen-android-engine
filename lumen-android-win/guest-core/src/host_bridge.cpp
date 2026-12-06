// The engine's OS-facing pieces inside liblumen-core.so, on top of the host API (lumen_host_api.h):
// logger backend, mcpelauncher/linker.h extras, HookManager, and stubs for what has no host side yet.
#include <lumen_guest.h>
#include <log.h>
#include <mcpelauncher/linker.h>
#include <mcpelauncher/hook.h>
#include <libc_shim.h>
#include <file_picker_factory.h>
#include <android/log.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

const LumenHostApi* lumen_api;

// ---- logger (Log::*) -> the host's log file ----
void Log::vlog(LogLevel level, const char* tag, const char* text, va_list args) {
    char buffer[4096];
    int len = vsnprintf(buffer, sizeof(buffer), text, args);
    if (len >= (int) sizeof(buffer))
        len = sizeof(buffer) - 1;
    while (len > 0 && (buffer[len - 1] == '\r' || buffer[len - 1] == '\n'))
        buffer[--len] = '\0';
    int prio = ANDROID_LOG_VERBOSE + (int) level; // TRACE..ERROR -> 2..6
    if (lumen_api)
        lumen_api->log(prio, tag, buffer);
    else // static constructors run before lumen_core_main hands over the table
        __android_log_write(prio, tag, buffer);
}

// ---- mcpelauncher/linker.h: the parts libdl has not ----
static std::vector<LumenSymbol> toSymbols(const std::unordered_map<std::string, void*>& symbols) {
    std::vector<LumenSymbol> ret;
    ret.reserve(symbols.size());
    for (auto const& s : symbols)
        ret.push_back({s.first.c_str(), s.second});
    return ret;
}

void* linker::load_library(const char* name, const std::unordered_map<std::string, void*>& symbols) {
    auto s = toSymbols(symbols);
    return lumen_api->load_library(name, s.size(), s.data());
}

int linker::unload_library(void* handle) {
    return lumen_api->unload_library(handle);
}

void linker::relocate(void* handle, const std::unordered_map<std::string, void*>& symbols) {
    auto s = toSymbols(symbols);
    lumen_api->relocate(handle, s.size(), s.data());
}

size_t linker::get_library_base(void* handle) {
    return lumen_api->get_library_base(handle);
}

void linker::get_library_code_region(void* handle, size_t& base, size_t& size) {
    lumen_api->get_library_code_region(handle, &base, &size);
}

int linker::dlclose_unlocked(void* handle) {
    return lumen_api->dlclose_unlocked(handle);
}

// ---- HookManager ----
HookManager HookManager::instance;

void HookManager::addLibrary(void* handle) { lumen_api->hook_add_library(handle); }
void HookManager::removeLibrary(void* handle) { lumen_api->hook_remove_library(handle); }
HookManager::HookInstance* HookManager::createHook(void* lib, const char* symbolName, void* replacement, void** orig) {
    return (HookInstance*) lumen_api->hook_create(lib, symbolName, replacement, orig);
}
void HookManager::deleteHook(HookInstance* hook) { lumen_api->hook_delete(hook); }
void HookManager::applyHooks() { lumen_api->hook_apply(); }

// pure string helper, same as mcpelauncher-core/src/hook.cpp (that file edits linker internals, so it lives in the host)
std::string HookManager::translateConstructorName(const char *name) {
    const char* s = name;
    auto sl = strlen(name);
    const char* se = name + sl;
    if (sl < 2 || memcmp(name, "_Z", 2) != 0)
        return std::string();
    s += 2;
    while (s < se) {
        if (*s == 'N') {
            ++s;
            continue;
        }
        char* ret;
        long len = std::strtol(s, &ret, 10);
        if (s == ret)
            break;
        s = ret + len;
    }
    if (s >= se)
        return std::string();
    if (se - s >= 2 && s[0] == 'C' && s[1] == '2') {
        std::string ret (name);
        ret[s - name + 1] = '1';
        return ret;
    }
    return std::string();
}

// ---- libc: the host made libc.so before lumen_core_main, so MinecraftUtils::getLibCSymbols has nothing to add ----
std::vector<shim::shimmed_symbol> shim::get_shimmed_symbols() {
    return {};
}

// ---- file picker: none yet; MainActivity catches this and cancels the pick ----
std::unique_ptr<FilePicker> FilePickerFactory::createFilePicker() {
    throw std::runtime_error("no file picker in the Windows guest core yet");
}
