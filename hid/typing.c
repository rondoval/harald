/* SPDX-License-Identifier: MPL-2.0 */
/*
 * typing.c - the keys typed before and the repeat of the key held, for an
 * input.device that does neither (typing.h).
 */

#include "hid/typing.h"

/**
 * typing_sent() - A key's down event went out: it is the key before from now on.
 * @typing: the keys typed
 * @code: its Amiga raw key code
 * @qualifier: the low octet of its event's qualifiers
 *
 * Not for a qualifier key, and not for a repeat.
 */
void typing_sent(struct Typing *typing, UBYTE code, UBYTE qualifier)
{
    typing->before[1] = typing->before[0];
    typing->before[0].code = code;
    typing->before[0].qualifier = qualifier;
}

/**
 * typing_hold() - A key that repeats went down: it takes over from the key held before it.
 * @typing: the keys typed
 * @usage: its usage ID
 * @now: the time
 * @delay: how long until it repeats
 * @period: the time between its repeats
 */
void typing_hold(struct Typing *typing, UWORD usage, ULONG now, ULONG delay, ULONG period)
{
    typing->held = usage;
    typing->due = now + delay;
    typing->period = period;
}

/**
 * typing_release() - A key went up: it repeats no more.
 * @typing: the keys typed
 * @usage: its usage ID
 *
 * Another key that is held goes on repeating.
 */
void typing_release(struct Typing *typing, UWORD usage)
{
    if (typing->held == usage)
    {
        typing->held = TYPING_NO_KEY;
    }
}

/**
 * typing_repeat() - Whether the key held is to be sent once more now.
 * @typing: the keys typed
 * @now: the time
 *
 * The next repeat is a period from now: what a busy system missed is not
 * made up for.
 *
 * Return: TRUE when a repeat is due; typing->held is the key.
 */
BOOL typing_repeat(struct Typing *typing, ULONG now)
{
    if (typing_wait(typing, now) != 0)
    {
        return FALSE;
    }
    typing->due = now + typing->period;

    return TRUE;
}

/**
 * typing_wait() - How long until the key held repeats.
 * @typing: the keys typed
 * @now: the time
 *
 * Return: milliseconds, 0 when a repeat is due, TYPING_WAIT_FOREVER when no key is held.
 */
ULONG typing_wait(const struct Typing *typing, ULONG now)
{
    LONG left = (LONG)(typing->due - now);

    if (typing->held == TYPING_NO_KEY)
    {
        return TYPING_WAIT_FOREVER;
    }

    return left > 0 ? (ULONG)left : 0;
}
