/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2002 Xodnizel
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

// FCEUXK: the fceu-server client that lived here is gone. Network Play (NETMOO) now uses the
// FCEUXK native netplay protocol (fk_netplay.cpp, src/fceuxk/netglue.h). The core's old netplay
// code (src/netplay.cpp) still links against these driver functions; it never starts because
// nothing calls FCEUI_NetplayStart, and these stubs refuse any traffic.

#include "common.h"
#include "../../driver.h"

int FCEUD_SendData(void *, uint32)
{
	return 0;
}

int FCEUD_RecvData(void *, uint32)
{
	return 0;
}

void FCEUD_NetplayText(uint8 *)
{
}

void FCEUD_NetworkClose(void)
{
	extern int FCEUnetplay;
	if (FCEUnetplay)
		FCEUI_NetplayStop();
}
