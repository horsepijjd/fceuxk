/* FCEUXK - Advanced AVI Options (Win32)
 *
 * Copyright notice for this file:
 *  Copyright (C) 2026 FCEUXK contributors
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
 */

#include "common.h"
#include "fk_avi.h"
#include "fk_avi_resource.h"

bool fkAviOpenDML = true;
bool fkAviAcmCompression = true;
bool fkAviUseDwStart = true;

CFGSTRUCT FkAviConfig[] = {
	AC(fkAviOpenDML),
	AC(fkAviAcmCompression),
	AC(fkAviUseDwStart),
	ENDCFGSTRUCT
};

static void UpdateDwStartState(HWND dialog)
{
	// dwStart only matters when an ACM codec can add delay.
	EnableWindow(GetDlgItem(dialog, IDC_FK_AVI_DWSTART), IsDlgButtonChecked(dialog, IDC_FK_AVI_ACM) == BST_CHECKED);
}

static INT_PTR CALLBACK AdvancedAviProc(HWND dialog, UINT message, WPARAM wParam, LPARAM)
{
	switch (message)
	{
	case WM_INITDIALOG:
		CheckDlgButton(dialog, IDC_FK_AVI_OPENDML, fkAviOpenDML ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dialog, IDC_FK_AVI_ACM, fkAviAcmCompression ? BST_CHECKED : BST_UNCHECKED);
		CheckDlgButton(dialog, IDC_FK_AVI_DWSTART, fkAviUseDwStart ? BST_CHECKED : BST_UNCHECKED);
		UpdateDwStartState(dialog);
		return TRUE;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDC_FK_AVI_ACM:
			UpdateDwStartState(dialog);
			return TRUE;
		case IDOK:
			fkAviOpenDML = IsDlgButtonChecked(dialog, IDC_FK_AVI_OPENDML) == BST_CHECKED;
			fkAviAcmCompression = IsDlgButtonChecked(dialog, IDC_FK_AVI_ACM) == BST_CHECKED;
			fkAviUseDwStart = IsDlgButtonChecked(dialog, IDC_FK_AVI_DWSTART) == BST_CHECKED;
			EndDialog(dialog, IDOK);
			return TRUE;
		case IDCANCEL:
			EndDialog(dialog, IDCANCEL);
			return TRUE;
		}
		break;
	case WM_CLOSE:
		EndDialog(dialog, IDCANCEL);
		return TRUE;
	}
	return FALSE;
}

void FkAviShowAdvancedOptions(HWND parent)
{
	DialogBox(fceu_hInstance, MAKEINTRESOURCE(IDD_FK_AVI_ADVANCED), parent, AdvancedAviProc);
}
