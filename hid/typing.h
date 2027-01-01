/* SPDX-License-Identifier: MPL-2.0 */
/*
 * typing.h - what input.device before V47 leaves to whoever sends it keys.
 *
 * From V47 (AmigaOS 3.2) on, input.device takes a key with IND_ADDEVENT
 * and treats it as its own keyboard's: it puts the two keys typed before
 * into the event, which the system needs for dead keys (an accent typed
 * before its letter), and repeats the key while it is held. An older one
 * only takes events as they are, with IND_WRITEEVENT: the sender does
 * both. This is that part, and it does as input.device 47.1 was seen to:
 *
 * - The keys before are those that went down. Qualifiers (Shift, Ctrl,
 *   Alt, Amiga, Caps Lock) do not count, and neither do keys going up.
 * - The last key that went down repeats, after a delay and then at a
 *   steady period, until it goes up or another key goes down. A repeat has
 *   the held key itself as the key before.
 *
 * It makes no operating-system calls: the caller sends the events and
 * tells the time, in milliseconds that may wrap.
 */

#ifndef HARALD_HID_TYPING_H
#define HARALD_HID_TYPING_H

#include <exec/types.h>

#define TYPING_KEYS_BEFORE 2u             /* the keys before that an event names */
#define TYPING_NO_KEY 0u                  /* no key is held: the usage ID the Keyboard page reserves */
#define TYPING_WAIT_FOREVER 0xFFFFFFFFu   /* typing_wait(): no key repeats */

/* A key that was typed, as an input event names it: a struct InputEvent's ie_Prev1DownCode and ie_Prev1DownQual. */
struct TypedKey
{
    UBYTE code;      /* its Amiga raw key code */
    UBYTE qualifier; /* the low octet of its event's qualifiers */
};

/* The keys typed before and the key held. All zeros: nothing was typed yet. */
struct Typing
{
    struct TypedKey before[TYPING_KEYS_BEFORE]; /* the keys before, the last one first */
    ULONG due;                                  /* when the key held repeats next */
    ULONG period;                               /* the time between its repeats */
    UWORD held;                                 /* the usage ID of the key held, TYPING_NO_KEY for none */
};

void typing_sent(struct Typing *typing, UBYTE code, UBYTE qualifier);
void typing_hold(struct Typing *typing, UWORD usage, ULONG now, ULONG delay, ULONG period);
void typing_release(struct Typing *typing, UWORD usage);
BOOL typing_repeat(struct Typing *typing, ULONG now);
ULONG typing_wait(const struct Typing *typing, ULONG now);

#endif /* HARALD_HID_TYPING_H */
