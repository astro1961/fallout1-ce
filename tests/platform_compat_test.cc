#include "platform_compat.h"

#include <assert.h>
#include <string.h>

using namespace fallout;

int main()
{
    char drive[COMPAT_MAX_DRIVE];
    char dir[COMPAT_MAX_DIR];
    char fname[COMPAT_MAX_FNAME];
    char ext[COMPAT_MAX_EXT];

    // Dot in parent directory must NOT confuse extension parsing of extensionless file.
    compat_splitpath("/home/user/.local/share/fallout", drive, dir, fname, ext);
    assert(strcmp(drive, "") == 0);
    assert(strcmp(dir, "/home/user/.local/share/") == 0);
    assert(strcmp(fname, "fallout") == 0);
    assert(strcmp(ext, "") == 0);

    // Normal file with extension and dot in parent directory.
    compat_splitpath("/home/user/.config/fallout.cfg", drive, dir, fname, ext);
    assert(strcmp(dir, "/home/user/.config/") == 0);
    assert(strcmp(fname, "fallout") == 0);
    assert(strcmp(ext, ".cfg") == 0);

    // Leading // drive prefix.
    compat_splitpath("//c/dir/file.dat", drive, dir, fname, ext);
    assert(strcmp(drive, "//") == 0); // truncated to COMPAT_MAX_DRIVE-1 == 2
    assert(strcmp(dir, "/dir/") == 0);
    assert(strcmp(fname, "file") == 0);
    assert(strcmp(ext, ".dat") == 0);

    // compat_windows_path_to_native
    char winPath[] = "DATA\\MAPS\\VAULT13.MAP";
    compat_windows_path_to_native(winPath);
    assert(strcmp(winPath, "DATA/MAPS/VAULT13.MAP") == 0);

    // getFileSize(NULL) must not crash.
    assert(getFileSize(NULL) == -1);

    return 0;
}
