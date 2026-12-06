// PathHelper for liblumen-core.so (replaces mcpelauncher-common/src/path_helper.cpp): no XDG/HOME/passwd or
// /proc/self/exe lookups at static-init time; lumen_core_main sets game/data/cache dirs from -dg/-dd/-dc or
// the host's defaults. Data files are looked up in the data dir only, plus LUMEN_SQLITE_PATH for libsqliteX.so.
#include <mcpelauncher/path_helper.h>
#include <log.h>
#include <unistd.h>
#include <sys/stat.h>
#include <cstdlib>
#include <stdexcept>

std::string const PathHelper::appDirName = "mcpelauncher";
PathHelper::PathInfo PathHelper::pathInfo;

PathHelper::PathInfo::PathInfo() {
}

std::string PathHelper::getWorkingDir() {
    char cwd[256];
    if (!getcwd(cwd, sizeof(cwd)))
        return std::string();
    return std::string(cwd) + "/";
}

std::string PathHelper::getParentDir(std::string const& path) {
    auto i = path.rfind('/', path.length() - 1);
    if (i == std::string::npos)
        return std::string();
    return path.substr(0, i);
}

bool PathHelper::fileExists(std::string const& path) {
    struct stat sb;
    return !stat(path.c_str(), &sb);
}

std::string PathHelper::findDataFile(std::string const& path) {
    std::string p = getPrimaryDataDirectory() + path;
    if (fileExists(p))
        return p;
    static const std::string sqlite = std::string("lib/") + getAbiDir() + "/libsqliteX.so";
    if (path == sqlite) {
        const char* env = getenv("LUMEN_SQLITE_PATH");
        if (env && fileExists(env))
            return env;
        // shortcut: a name the host linker cannot find, so loadMinecraftLib logs "Failed to load sqlite3" and goes on
        Log::warn("PathHelper", "LUMEN_SQLITE_PATH is not set or missing, the game keeps its own sqlite");
        return "libsqliteX.so";
    }
    throw std::runtime_error("Failed to find data file: " + path);
}

void PathHelper::findAllDataFiles(std::string const& path, std::function<void(std::string)> f) {
    std::string p = getPrimaryDataDirectory() + path;
    if (fileExists(p))
        f(p);
}

const char *PathHelper::getAbiDir() {
    return "x86_64";
}
