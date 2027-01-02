/* SPDX-License-Identifier: MPL-2.0 */
/*
 * board.c - the logic program for what btuart.device takes from the device
 * tree (tests/README.md): transport/btuart/board.c over a tree the harness
 * serves, with a mailbox.resource and a pin controller of this program's own.
 *
 *     LogicBoard tree=<file> <step>...
 *
 *     tree=<file>      the blob devicetree.resource serves. Always the first step
 *     mailbox=<rate>   there is a mailbox.resource; the UART's clock runs at <rate> Hz
 *     find             board_find(), then what it read: .found, .kind, .registers, .interrupt, .rate, .baud,
 *                      .gpio, .power, .clock, .chip, .address, .pin.K (number, function and pull), .extra.K (the
 *                      chip's own packet types: type and length)
 *     word=<index>,<value>   what the pin controller's word <index> holds before the next pins
 *     pins             board_set_pins() over registers of memory, each octet PIN_PATTERN before: .function.K and
 *                      .pull.K by register, and .latched.K (pin and GPPUD's code) for each pull a BCM2835 took;
 *                      .set is what it returned, .word.K the first words, for a BCM2712
 *     power=<on>       board_power(), 0 or 1: .line and .level are what the mailbox was asked for, .data and
 *                      .direction the two registers of a BCM2712's GPIO block, in memory and all ones at first,
 *                      .bank1.data and .bank1.direction its second bank's
 *
 * It runs under vamos only: board.c talks to exec and the two resources.
 */

#include <stdio.h>
#include <string.h>

#include <exec/libraries.h>

#include <bcm_gpio.h>
#include <iomem.h>

#include <emu68test/kv.h>
#include <emu68test/logic.h>

#include "transport/btuart/board.h"

#define LVO_OPEN_RESOURCE (-498)  /* exec.library's OpenResource() */
#define LVO_GET_CLOCK_RATE (-18)  /* mailbox.resource's MB_GetClockRate() */
#define LVO_SET_GPIO_STATE (-60)  /* and its MB_SetGPIOState() */
#define MAILBOX_SLOTS 10u         /* the functions mailbox.resource has */
#define MAILBOX_CLOCK_UART 2u     /* the mailbox's number of the UART clock */
#define PIN_PATTERN 0xFF          /* each octet of the pin controller before board_set_pins() */
#define REGISTER_BITS 32u         /* pins in one of the BCM2835's pull clock registers */
#define TEXT_MAX 40u              /* room for a fact's text */
#define WORDS 12u                 /* words of the pin controller a script can set: a BCM2712 has as many */
#define GPIO_WORDS 16u            /* words of the BCM2712's GPIO block: two banks */
#define GPIO_DATA 1u              /* the word with the first bank's levels */
#define GPIO_DIRECTION 2u         /* and with its directions */
#define GPIO_BANK 8u              /* words from one bank to the next */

/* The program's state. */
struct Program
{
    struct Board board;                       /* what board_find() fills */
    tGpioRegs    pinController;               /* the pin controller's registers */
    APTR         deviceTree;                  /* devicetree.resource, NULL until a tree is served */
    APTR         mailbox;                     /* mailbox.resource, NULL without it */
    ULONG        clockRate;                   /* what it says of the UART clock, in Hz */
    LONG         line;                        /* the last line it was asked to switch, -1 for none */
    ULONG        level;                       /* and to what */
    ULONG        words[WORDS];                /* what a script put into the pin controller */
    BOOL         given[WORDS];                /* which of them it did */
    __le32       gpioBlock[GPIO_WORDS];       /* a BCM2712's GPIO block */
    ULONG        latchedCount;                /* the pulls a BCM2835 took */
    struct BoardPin latched[BOARD_PINS_MAX];  /* them: the pin, and as its pull GPPUD's code */
};

static struct Program program;

/**
 * stub_open_resource() - exec.library's OpenResource().
 * @name: the resource's name (A1)
 *
 * The harness's own knows one resource at a time.
 *
 * Return: the resource; NULL when the script gave none of that name.
 */
static APTR stub_open_resource(const char *name asm("a1"))
{
    if (strcmp(name, "devicetree.resource") == 0)
    {
        return program.deviceTree;
    }

    return strcmp(name, "mailbox.resource") == 0 ? program.mailbox : NULL;
}

/**
 * stub_get_clock_rate() - mailbox.resource's MB_GetClockRate().
 * @clock: the clock's number (D0)
 *
 * Return: the script's rate for the UART clock, 0 for any other.
 */
static ULONG stub_get_clock_rate(ULONG clock asm("d0"))
{
    return clock == MAILBOX_CLOCK_UART ? program.clockRate : 0;
}

/**
 * stub_set_gpio_state() - mailbox.resource's MB_SetGPIOState().
 * @line: the line (D0)
 * @level: 0 or 1 (D1)
 *
 * Return: 0.
 */
static ULONG stub_set_gpio_state(ULONG line asm("d0"), ULONG level asm("d1"))
{
    program.line = (LONG)line;
    program.level = level;

    return 0;
}

static const struct FakeFunction execFunctions[] = {{LVO_OPEN_RESOURCE, (APTR)stub_open_resource}};
static const struct FakeFunction mailboxFunctions[] = {
    {LVO_GET_CLOCK_RATE, (APTR)stub_get_clock_rate},
    {LVO_SET_GPIO_STATE, (APTR)stub_set_gpio_state},
};

/**
 * delay_us() - Stand in for emu68-common's wait: see which pull the BCM2835's pin controller takes.
 * @clock: the clock the wait is timed with
 * @us: how long, unused
 *
 * gpioSetPullBcm2835() waits while a pin's bit is in the pull clock register; the pull in GPPUD is then
 * that pin's. A wait on a clock that is not the board's is not seen.
 */
void delay_us(const struct clock *clock, u32 us)
{
    const tGpioRegs *registers = &program.pinController;

    (void)us;
    for (ULONG pin = 0; clock == &program.board.clock && pin < LOGIC_COUNT_OF(registers->GPPUDCLK) * REGISTER_BITS;
         pin++)
    {
        ULONG clocked = mmio_read32(&registers->GPPUDCLK[pin / REGISTER_BITS]) >> (pin % REGISTER_BITS);

        if ((clocked & 1u) != 0 && program.latchedCount < BOARD_PINS_MAX)
        {
            program.latched[program.latchedCount++] =
                (struct BoardPin){.number = (UBYTE)pin, .pull = (UBYTE)mmio_read32(&registers->GPPUD)};
        }
    }
}

/**
 * step_tree() - Serve a blob.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the file
 *
 * Return: FALSE for a file that is no tree.
 */
static BOOL step_tree(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    state->deviceTree = operands != NULL ? logic_devicetree_file(operands) : NULL;

    return (BOOL)(state->deviceTree != NULL);
}

/**
 * step_mailbox() - Have a mailbox.resource.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: the UART clock's rate
 *
 * Return: FALSE for a rate that is no number.
 */
static BOOL step_mailbox(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    state->mailbox = fake_library_create("mailbox.resource", MAILBOX_SLOTS, sizeof(struct Library), NULL,
                                         mailboxFunctions, LOGIC_COUNT_OF(mailboxFunctions));

    return logic_numbers(operands, &state->clockRate, 1);
}

/**
 * print_hex() - Print a number of the board in hexadecimal.
 * @prefix: the step's prefix
 * @name: the fact's name
 * @value: the number
 */
static void print_hex(const char *prefix, const char *name, ULONG value)
{
    char key[LOGIC_KEY_TEXT];

    logic_key(key, prefix, "%s", name);
    kv_hex(key, value);
}

/**
 * print_pins() - Print the pins the board has for its UART.
 * @board: the board
 * @prefix: the step's prefix
 */
static void print_pins(const struct Board *board, const char *prefix)
{
    char key[LOGIC_KEY_TEXT];
    char text[TEXT_MAX];

    for (ULONG index = 0; index < board->pinCount; index++)
    {
        const struct BoardPin *pin = &board->pins[index];

        logic_key(key, prefix, ".pin.%lu", (unsigned long)index);
        snprintf(text, sizeof(text), "%u %u %u", pin->number, pin->function, pin->pull);
        kv_str(key, text);
    }
}

/**
 * print_extras() - Print the packet types of its own the chip has.
 * @board: the board
 * @prefix: the step's prefix
 */
static void print_extras(const struct Board *board, const char *prefix)
{
    char key[LOGIC_KEY_TEXT];
    char text[TEXT_MAX];

    for (ULONG index = 0; index < board->extraCount; index++)
    {
        const struct H4Extra *extra = &board->extras[index];

        logic_key(key, prefix, ".extra.%lu", (unsigned long)index);
        snprintf(text, sizeof(text), "%u %u", extra->type, extra->length);
        kv_str(key, text);
    }
}

/**
 * step_find() - Read the board, and print what was read, also of one that is refused.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_find(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    struct Board *board = &state->board;
    char key[LOGIC_KEY_TEXT];
    char address[TEXT_MAX] = "none";

    (void)operands;
    memset(board, 0, sizeof(*board));
    memset(state->gpioBlock, PIN_PATTERN, sizeof(state->gpioBlock));
    logic_print_flag(prefix, ".found", board_find(logic_exec(), board));
    logic_print_text(prefix, ".kind", board->uartOps != NULL ? board->uartOps->compatible : "none");
    print_hex(prefix, ".registers", (ULONG)board->uartRegisters);
    print_hex(prefix, ".gpio", (ULONG)board->pinRegisters);
    print_hex(prefix, ".power", (ULONG)board->powerRegisters);
    print_hex(prefix, ".clock", (ULONG)board->clock.count);
    /* The number at the GIC, which is what gic400.library takes */
    logic_key(key, prefix, ".interrupt");
    kv_num(key, board->interrupt.controller != NULL ? CDT_GetGicNumber(state->deviceTree, &board->interrupt) : -1);
    logic_print_number(prefix, ".rate", board->uartClock);
    logic_print_number(prefix, ".baud", board->maxBaud);
    logic_print_text(prefix, ".chip", board->chip);
    if (board->addressValid)
    {
        const UBYTE *octets = board->address;

        snprintf(address, sizeof(address), "%02x %02x %02x %02x %02x %02x", octets[0], octets[1], octets[2],
                 octets[3], octets[4], octets[5]);
    }
    logic_print_text(prefix, ".address", address);
    print_pins(board, prefix);
    print_extras(board, prefix);

    return TRUE;
}

/**
 * step_word() - Have a word in the pin controller before its pins are set.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <index>,<value>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_word(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG values[2];

    (void)prefix;
    if (!logic_numbers(operands, values, LOGIC_COUNT_OF(values)) || values[0] >= WORDS)
    {
        return FALSE;
    }
    state->words[values[0]] = values[1];
    state->given[values[0]] = TRUE;

    return TRUE;
}

/**
 * print_words() - Print the pin controller's first words.
 * @registers: the pin controller
 * @prefix: the step's prefix
 */
static void print_words(const __le32 *registers, const char *prefix)
{
    char name[TEXT_MAX];

    for (ULONG index = 0; index < WORDS; index++)
    {
        snprintf(name, sizeof(name), ".word.%lu", (unsigned long)index);
        print_hex(prefix, name, mmio_read32(&registers[index]));
    }
}

/**
 * step_pins() - Set the UART's pins up on registers of memory, and print these.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: unused
 *
 * Return: FALSE when no pin controller was found.
 */
static BOOL step_pins(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    tGpioRegs *registers = &state->pinController;
    char name[TEXT_MAX];

    (void)operands;
    if (state->board.pinController == NULL)
    {
        return FALSE;
    }
    memset(registers, PIN_PATTERN, sizeof(*registers));
    memset(registers->GPPUDCLK, 0, sizeof(registers->GPPUDCLK));
    state->latchedCount = 0;
    state->board.pinRegisters = registers;
    for (ULONG index = 0; index < WORDS; index++)
    {
        if (state->given[index])
        {
            mmio_write32(state->words[index], (__le32 *)registers + index);
        }
    }
    logic_print_flag(prefix, ".set", board_set_pins(logic_exec(), &state->board));
    print_words((const __le32 *)registers, prefix);
    for (ULONG index = 0; index < LOGIC_COUNT_OF(registers->GPFSEL); index++)
    {
        snprintf(name, sizeof(name), ".function.%lu", (unsigned long)index);
        print_hex(prefix, name, mmio_read32(&registers->GPFSEL[index]));
    }
    for (ULONG index = 0; index < LOGIC_COUNT_OF(registers->GPIO_PUP_PDN_CNTRL_REG); index++)
    {
        snprintf(name, sizeof(name), ".pull.%lu", (unsigned long)index);
        print_hex(prefix, name, mmio_read32(&registers->GPIO_PUP_PDN_CNTRL_REG[index]));
    }
    for (ULONG index = 0; index < state->latchedCount; index++)
    {
        char text[TEXT_MAX];

        snprintf(name, sizeof(name), ".latched.%lu", (unsigned long)index);
        snprintf(text, sizeof(text), "%u %u", state->latched[index].number, state->latched[index].pull);
        logic_print_text(prefix, name, text);
    }

    return TRUE;
}

/**
 * step_power() - Switch the controller, and print what the mailbox was asked for.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: 1 for on, 0 for off
 *
 * Return: FALSE for operands that are neither.
 */
static BOOL step_power(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    char key[LOGIC_KEY_TEXT];
    ULONG on = 0;

    if (!logic_numbers(operands, &on, 1) || on > 1)
    {
        return FALSE;
    }
    state->line = -1;
    if (state->board.power == BOARD_POWER_GPIO)
    {
        state->board.powerRegisters = state->gpioBlock;
    }
    board_power(logic_exec(), &state->board, (BOOL)on);
    logic_key(key, prefix, ".line");
    kv_num(key, state->line);
    logic_print_number(prefix, ".level", state->level);
    print_hex(prefix, ".data", mmio_read32(&state->gpioBlock[GPIO_DATA]));
    print_hex(prefix, ".direction", mmio_read32(&state->gpioBlock[GPIO_DIRECTION]));
    print_hex(prefix, ".bank1.data", mmio_read32(&state->gpioBlock[GPIO_BANK + GPIO_DATA]));
    print_hex(prefix, ".bank1.direction", mmio_read32(&state->gpioBlock[GPIO_BANK + GPIO_DIRECTION]));

    return TRUE;
}

/**
 * print_state() - After each step: nothing but the balance of Forbid().
 * @context: the program, unused
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    char key[LOGIC_KEY_TEXT];

    (void)context;
    logic_key(key, prefix, ".forbids");
    kv_num(key, logic_forbids());
}

static const struct LogicStep steps[] = {
    {"tree", step_tree}, {"mailbox", step_mailbox}, {"find", step_find},
    {"word", step_word}, {"pins", step_pins},       {"power", step_power},
};

static const struct LogicProgram boardProgram = {"board", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * main() - Run the script.
 * @argc: how many arguments
 * @argv: the steps
 *
 * Return: logic_main()'s.
 */
int main(int argc, char **argv)
{
    fake_library_model((struct Library *)logic_exec(), execFunctions, LOGIC_COUNT_OF(execFunctions));

    return logic_main(&boardProgram, &program, argc, argv);
}
