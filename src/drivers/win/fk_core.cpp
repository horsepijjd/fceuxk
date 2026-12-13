// FCEUXK Win32 glue for the core stream: ROM database resource, chat prompt input,
// Matterbridge and automatic movie dialogs, configuration.
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).

#include "common.h"
#include "fk_core.h"
#include "fk_core_res.h"
#include "../../fceuxk/romdb.h"

// ---- ROM database: RCDATA resource -------------------------------------------------------------
const uint8_t *FK_RomDbBlob(size_t *size)
{
	*size = 0;
	HMODULE module = GetModuleHandle(NULL);
	HRSRC entry = FindResource(module, MAKEINTRESOURCE(IDR_FK_ROMDB), RT_RCDATA);
	if (!entry)
		return NULL;
	HGLOBAL resource = LoadResource(module, entry);
	const uint8_t *data = resource ? static_cast<const uint8_t *>(LockResource(resource)) : NULL;
	if (data)
		*size = SizeofResource(module, entry);
	return data;
}
