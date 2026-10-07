// Shared VERSIONINFO block; the including .rc defines PTLE_FILE_DESC, PTLE_INTERNAL, PTLE_ORIGINAL
// and PTLE_FILETYPE before including this file.
#include <winver.h>
#include "version.h"

VS_VERSION_INFO VERSIONINFO
FILEVERSION     PTLE_VER_MAJOR, PTLE_VER_MINOR, PTLE_VER_PATCH, 0
PRODUCTVERSION  PTLE_VER_MAJOR, PTLE_VER_MINOR, PTLE_VER_PATCH, 0
FILEFLAGSMASK   VS_FFI_FILEFLAGSMASK
FILEFLAGS       0
FILEOS          VOS_NT_WINDOWS32
FILETYPE        PTLE_FILETYPE
FILESUBTYPE     0
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904B0"
        BEGIN
            VALUE "CompanyName",      "ptlefix project"
            VALUE "FileDescription",  PTLE_FILE_DESC
            VALUE "FileVersion",      PTLE_VER_STR
            VALUE "InternalName",     PTLE_INTERNAL
            VALUE "OriginalFilename", PTLE_ORIGINAL
            VALUE "ProductName",      "ptlefix - fixes and enhancements for PITFALL: The Lost Expedition (PC)"
            VALUE "ProductVersion",   PTLE_VER_STR
            VALUE "LegalCopyright",   "Copyright (C) 2026 L\351o. Unofficial fan project, not affiliated with Activision or Aspyr."
            VALUE "Comments",         "Fan-made, unofficial. Third-party: Dear ImGui (MIT), stb (public domain), Patrick Hand fonts (OFL)."
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0409, 1200
    END
END
