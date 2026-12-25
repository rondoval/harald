/* SPDX-License-Identifier: MPL-2.0 */
/*
 * proto/exec.h for the native build of the core: the one call the test
 * harness names (testing/src/kv.c of emu68-common), in a function no native
 * program uses. The linker leaves that function out, so nothing defines it.
 */

#ifndef PROTO_EXEC_H
#define PROTO_EXEC_H

#include <exec/types.h>

APTR OpenResource(CONST_STRPTR name);

#endif /* PROTO_EXEC_H */
