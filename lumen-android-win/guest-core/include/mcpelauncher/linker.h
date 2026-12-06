#pragma once
// liblumen-core.so's mcpelauncher/linker.h (shadows mcpelauncher-linker/public_include/mcpelauncher/linker.h):
// the dl* part is the guest's normal libdl (the host linker behind it, which also understands the
// mcpelauncher hook entries of android_dlextinfo); the rest goes to the host API (host_bridge.cpp).

#include <unordered_map>
#include <string>
#include <dlfcn.h>
#include <link.h>
// the engine's dlext.h: android_dlextinfo with mcpelauncher_hooks (the NDK's <android/dlext.h> must not be included too)
#include "../../../../mcpelauncher-linker/bionic/libc/include/android/dlext.h"

namespace linker {

    inline void *dlopen(const char* filename, int flags) {
        return ::dlopen(filename, flags);
    }

    inline void *dlopen_ext(const char* filename, int flags, const android_dlextinfo* extinfo) {
        return ::android_dlopen_ext(filename, flags, extinfo);
    }

    inline void *dlsym(void *handle, const char *symbol) {
        return ::dlsym(handle, symbol);
    }

    inline int dladdr(const void* addr, Dl_info* info) {
        return ::dladdr(addr, info);
    }

    inline int dlclose(void* handle) {
        return ::dlclose(handle);
    }

    inline char *dlerror() {
        return ::dlerror();
    }

    inline int dl_iterate_phdr(int (*cb)(struct dl_phdr_info* info, size_t size, void *data), void *data) {
        return ::dl_iterate_phdr(cb, data);
    }

    // the host linker is set up before lumen_core_main and resolves bare library names in the game's lib dir
    inline void update_LD_LIBRARY_PATH(const char *) {}
    inline void init() {}

    void *load_library(const char *name, const std::unordered_map<std::string, void*> &symbols);
    int unload_library(void *);

    void relocate(void *handle, const std::unordered_map<std::string, void *> &symbols);

    size_t get_library_base(void *handle);

    void get_library_code_region(void *handle, size_t &base, size_t &size);

    int dlclose_unlocked(void* handle);

}
