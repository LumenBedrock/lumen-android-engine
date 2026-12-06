// Guest (bionic x86_64, SysV ABI) printf/scanf family and UTF-32 wide-char family.
#pragma once
#include <cstdio>
#include <cstddef>
#include <string>

// Registers every guest-facing function of guest_fmt.cpp and guest_wchar.cpp under its bionic name.
void lumen_fmt_add_symbols(void (*add)(const char* name, void* fn));

// Implemented by the main program.
extern "C" FILE* lumen_host_file(void* guest_file);   // guest FILE* (maybe inside __sF) -> host FILE*
extern "C" int* lumen_guest_errno();                  // guest thread-local errno, Linux numbering
void* lumen_guest_malloc(size_t n);                   // memory the guest may free()

// Internal, shared by guest_fmt.cpp and guest_wchar.cpp.
void lumen_wchar_add_symbols(void (*add)(const char* name, void* fn));
int lumen_utf8_encode(char32_t c, char* out);                 // 1..4 bytes, 0 if not a valid code point
std::u32string lumen_utf8_to_u32(const char* s, size_t n);    // invalid bytes become U+FFFD
