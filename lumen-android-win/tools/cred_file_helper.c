/* lumen-cred-file.exe: a Google-credentials helper for lumen-android.exe that answers from a file.
 * Called like the Linux launcher (`<helper> --request-google-credentials -v --mod <path>`, arguments ignored).
 * Copies the lines starting with "CRED" from the file named by LUMEN_CREDENTIALS_FILE to stderr and exits 0;
 * exits 1 with a message if the variable is unset or the file has no CRED= line.
 * Build: x86_64-w64-mingw32-gcc -O2 -s -o lumen-cred-file.exe cred_file_helper.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    const char* path = getenv("LUMEN_CREDENTIALS_FILE");
    if (!path || !*path) { fputs("LUMEN_CREDENTIALS_FILE is not set\n", stderr); return 1; }
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open the credentials file\n"); return 1; }
    char line[8192];
    int found = 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "CRED", 4)) {
            found |= !strncmp(line, "CRED=", 5);
            fputs(line, stderr);
        }
    fclose(f);
    if (!found) { fputs("no CRED= line in the credentials file\n", stderr); return 1; }
    return 0;
}
