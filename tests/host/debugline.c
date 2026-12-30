/* SPDX-License-Identifier: MPL-2.0 */
/*
 * debugline.c - emu68-common's debugline.h for the development host, which has no Emu68 log.
 *
 * The harness's kv.c can echo its lines to that log. The native programs never switch the echo on
 * (kv_debug_log()), but the linker wants the functions behind it.
 */

#include <debugline.h>

/**
 * debug_line_begin() - Prepare nothing.
 * @line: the line, unused
 * @DeviceTreeBase: devicetree.resource, unused
 */
void debug_line_begin(struct debug_line *line, APTR DeviceTreeBase)
{
    (void)line;
    (void)DeviceTreeBase;
}

/**
 * debug_line_puts() - Drop a text.
 * @line: the line, unused
 * @text: the text, unused
 */
void debug_line_puts(struct debug_line *line, const char *text)
{
    (void)line;
    (void)text;
}

/**
 * debug_line_end() - Write nothing.
 * @line: the line, unused
 */
void debug_line_end(struct debug_line *line)
{
    (void)line;
}
