/* FCEUXK - Advanced AVI Options (Win32)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FK_AVI_H
#define FK_AVI_H

#include <windows.h>
#include "../common/config.h"

// Saved in fceux.cfg as fkAviOpenDML, fkAviAcmCompression and fkAviUseDwStart.
extern bool fkAviOpenDML;
extern bool fkAviAcmCompression;
extern bool fkAviUseDwStart;
extern CFGSTRUCT FkAviConfig[];

// File > AVI/Wav > Advanced AVI Options... (ID_FK_AVI_ADVANCED).
void FkAviShowAdvancedOptions(HWND parent);

#endif
