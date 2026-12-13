#ifndef FCEUXK_VERSION_H
#define FCEUXK_VERSION_H

// FCEUXK identity. The emulation core remains FCEUX 2.8.1 (see src/version.h).
#define FCEUXK_NAME "FCEUXK"
#define FCEUXK_VERSION_STRING "0.1"
#define FCEUXK_CORE_VERSION_STRING "2.8.1"

// Window title, About boxes and logs.
#define FCEUXK_TITLE FCEUXK_NAME " " FCEUXK_VERSION_STRING " core " FCEUXK_CORE_VERSION_STRING

// Kaillera appName. Kaillera only matches games between clients that report the same name.
#define FCEUXK_KAILLERA_APP_NAME FCEUXK_NAME " " FCEUXK_VERSION_STRING

#endif
