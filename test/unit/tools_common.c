/*
 * Compile the tools' shared code into unit_tools_common.  Automake cannot
 * name a source file in another directory without subdir-objects.
 */
#include "../../tools/tiff_tools.c" /* NOLINT(bugprone-suspicious-include) */
