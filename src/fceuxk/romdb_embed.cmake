# FCEUXK - turns src/fceuxk/romdb.bin into a C++ source with FK_RomDbBlob().
# Usage: cmake -DINPUT=<romdb.bin> -DOUTPUT=<fk_romdb_blob.cpp> -P romdb_embed.cmake
# Win32 (vcxproj) builds embed the same file as an RCDATA resource instead.

if(NOT INPUT OR NOT OUTPUT)
	message(FATAL_ERROR "romdb_embed.cmake needs -DINPUT and -DOUTPUT")
endif()

file(READ "${INPUT}" FK_ROMDB_HEX HEX)
string(LENGTH "${FK_ROMDB_HEX}" FK_ROMDB_HEX_LENGTH)
math(EXPR FK_ROMDB_SIZE "${FK_ROMDB_HEX_LENGTH} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," FK_ROMDB_BYTES "${FK_ROMDB_HEX}")

file(WRITE "${OUTPUT}.tmp"
"// Generated from romdb.bin by src/fceuxk/romdb_embed.cmake. Do not edit.\n"
"#include <stddef.h>\n"
"#include <stdint.h>\n"
"\n"
"const uint8_t *FK_RomDbBlob(size_t *size);\n"
"\n"
"static const uint8_t fk_romdb_data[${FK_ROMDB_SIZE} + 1] = {\n"
"${FK_ROMDB_BYTES}\n"
"0x00 };\n"
"\n"
"const uint8_t *FK_RomDbBlob(size_t *size)\n"
"{\n"
"\t*size = ${FK_ROMDB_SIZE};\n"
"\treturn fk_romdb_data;\n"
"}\n")
file(RENAME "${OUTPUT}.tmp" "${OUTPUT}")
