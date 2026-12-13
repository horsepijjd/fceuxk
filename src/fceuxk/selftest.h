// FCEUXK - in-emulator self-test of the core modules (used by tests/fceuxk/run_selftest.ps1).
// Copyright (C) 2026 FCEUXK contributors. GPL-2.0-or-later (see COPYING).
//
// A driver calls FK_SelfTestRequest(logPath) at startup (Win32: environment variable
// FCEUXK_SELFTEST). On the first emulated frame of a loaded game the core runs the tests, writes
// PASS/FAIL lines to the log and exits the process with 0 (all passed) or 1. Optional:
// FCEUXK_SELFTEST_ROMDIR (folder with test ROMs for the catalog test) and
// FCEUXK_SELFTEST_MOVIEDIR (where test movies are written; default: the log's folder).

#ifndef FCEUXK_SELFTEST_H
#define FCEUXK_SELFTEST_H

void FK_SelfTestRequest(const char *logPath);
void FK_SelfTestPoll(void);   // core hook

#endif
