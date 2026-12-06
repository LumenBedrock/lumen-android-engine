// The Windows build loads libraries from plain files only; zip-embedded libraries (apk!/lib) are not supported.
#include <string_view>
struct ZipArchive;
struct ZipEntry;
int OpenArchiveFd(int, const char*, ZipArchive**, bool) { return -1; }
void CloseArchive(ZipArchive*) {}
int FindEntry(ZipArchive*, std::string_view, ZipEntry*) { return -1; }
