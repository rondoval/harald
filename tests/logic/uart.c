/* SPDX-License-Identifier: MPL-2.0 */
/*
 * uart.c - the logic program for the 16550 back end of btuart.device
 * (tests/README.md): transport/btuart/ns16550.c over a model of the UART.
 * The back end's source is included here, after its two register accesses
 * were given to the model.
 *
 *     LogicUart <step>...
 *
 * The back end's calls:
 *
 *     line=<baud>,<flags>      line(), with enum UartLineFlag
 *     hold=<0 or 1>            hold()
 *     send=<count>             send() of that many octets counting up from 0, as .sent
 *     service=<room>           service(), as .events (enum UartEvent) and .received (the octets in hexadecimal)
 *     idle                     idle(), as .idle
 *     stop                     stop()
 *
 * What happens to the UART:
 *
 *     arrive=<octet>,<errors>  an octet arrives, with these of the line status register's error bits
 *     lost                     an octet was lost: the receive FIFO was full
 *     waited                   received octets have waited for four characters' time, or seem to have
 *     emptied                  the transmit FIFO is empty; its last octet is on its way out
 *     quiet                    that octet has left too
 *     noise=<count>            the next reads of the IIR say that a modem line changed
 *
 * After each step: .out, what was written to the transmit FIFO in it; .reads, how often the receive register
 * was read; .divisor, .format (LCR), .modem (MCR) and .enabled (IER).
 *
 * The model is written from the 16550's register description. A change of the divisor clears the IER, as it was
 * seen to do on the BCM2712.
 */

#include <stdio.h>
#include <string.h>

#include <exec/types.h>

#include <iomem.h>

#include <emu68test/logic.h>

static ULONG model_read(const volatile void *address);
static void model_write(ULONG value, volatile void *address);

#undef mmio_read32
#undef mmio_write32
#define mmio_read32(address) model_read(address)
#define mmio_write32(value, address) model_write((value), (address))

#include "transport/btuart/ns16550.c"

#define CLOCK 96000000u      /* the UART's clock on a Pi 5, in Hz */
#define STRIDE 4u            /* octets from one register to the next */
#define REGISTERS 8u         /* registers a 16550 has */
#define FIFO 32u             /* octets in each FIFO */
#define TRIGGER 16u          /* received octets that ask for the interrupt: half a FIFO */
#define OCTETS_MAX 256u      /* the longest buffer a script may send */
#define HEX_PER_OCTET 2u     /* hexadecimal digits in an octet */
#define OCTET_MASK 0xFFu     /* one octet of a number */
#define DIVISOR_HIGH 8u      /* where DLM's bits are in the divisor */

/* The registers, by their number. */
enum ModelRegister : ULONG
{
    MODEL_DATA = 0,   /* receive buffer, transmit holding; the divisor's low octet */
    MODEL_IER = 1,    /* interrupt enable; the divisor's high octet */
    MODEL_IIR = 2,    /* interrupt identification; FIFO control */
    MODEL_LCR = 3,    /* line control */
    MODEL_MCR = 4,    /* modem control */
    MODEL_LSR = 5,    /* line status */
};

/* The bits the model acts on. */
enum ModelBit : ULONG
{
    MODEL_IER_RECEIVE = 0x01,   /* the receive causes are let through */
    MODEL_IER_EMPTY = 0x02,     /* the cause "transmit FIFO empty" is */
    MODEL_IER_STATUS = 0x04,    /* line errors are */
    MODEL_IIR_MODEM = 0x00,     /* cause: a modem line changed */
    MODEL_IIR_NOTHING = 0x01,   /* no cause */
    MODEL_IIR_EMPTY = 0x02,     /* cause: the transmit FIFO is empty */
    MODEL_IIR_RECEIVE = 0x04,   /* cause: the receive FIFO's level */
    MODEL_IIR_STATUS = 0x06,    /* cause: a line error */
    MODEL_IIR_WAITED = 0x0C,    /* cause: received octets have waited */
    MODEL_IIR_FIFOS = 0xC0,     /* always set: the FIFOs are on */
    MODEL_FCR_CLEAR_IN = 0x02,  /* empty the receive FIFO */
    MODEL_FCR_CLEAR_OUT = 0x04, /* empty the transmit FIFO */
    MODEL_LCR_DIVISOR = 0x80,   /* registers 0 and 1 are the divisor */
    MODEL_LSR_READY = 0x01,     /* an octet waits */
    MODEL_LSR_LOST = 0x02,      /* octets were lost */
    MODEL_LSR_EMPTY = 0x20,     /* the transmit FIFO is empty */
    MODEL_LSR_QUIET = 0x40,     /* and the line is quiet */
};

/* The UART. */
struct Model
{
    UBYTE registers[REGISTERS * STRIDE]; /* what the back end takes for the registers: only their addresses count */
    UBYTE octets[FIFO];                  /* the receive FIFO, oldest first */
    UBYTE errors[FIFO];                  /* each one's error bits in the LSR */
    ULONG arrived;                       /* how many octets it holds */
    ULONG leaving;                       /* octets in the transmit FIFO */
    ULONG divisor;                       /* DLL and DLM */
    ULONG enabled;                       /* IER */
    ULONG format;                        /* LCR */
    ULONG modem;                         /* MCR */
    ULONG noise;                         /* reads of the IIR that say a modem line changed */
    ULONG lost;                          /* MODEL_LSR_LOST until the LSR is read */
    BOOL  waited;                        /* the time-out's cause */
    BOOL  emptied;                       /* the cause "transmit FIFO empty" */
    BOOL  quiet;                         /* nothing is on its way out */
};

/* The program's state. */
struct Program
{
    struct Uart  uart;                                 /* the back end's */
    struct Model model;                                /* what it drives */
    UBYTE        sending[OCTETS_MAX];                  /* the buffer given to send() */
    char         out[OCTETS_MAX * HEX_PER_OCTET + 1u]; /* what was sent in this step, in hexadecimal */
    ULONG        outLength;                            /* its characters */
    ULONG        reads;                                /* reads of the receive register in this step */
};

static struct Program program = {.model = {.quiet = TRUE}};

/**
 * model_take() - The receive register is read: the oldest octet leaves the FIFO.
 * @model: the UART
 *
 * Return: the octet, 0 from an empty FIFO.
 */
static ULONG model_take(struct Model *model)
{
    UBYTE octet = model->octets[0];

    program.reads++;
    model->waited = FALSE;
    if (model->arrived == 0)
    {
        return 0;
    }
    model->arrived--;
    memmove(model->octets, model->octets + 1, model->arrived);
    memmove(model->errors, model->errors + 1, model->arrived);

    return octet;
}

/**
 * model_receive_cause() - The receive side's cause.
 * @model: the UART
 *
 * Return: the cause, MODEL_IIR_NOTHING when there is none or it is not let through.
 */
static ULONG model_receive_cause(const struct Model *model)
{
    BOOL damaged = (BOOL)(model->arrived != 0 && model->errors[0] != 0);

    if ((model->enabled & MODEL_IER_STATUS) && (model->lost != 0 || damaged))
    {
        return MODEL_IIR_STATUS;
    }
    if (!(model->enabled & MODEL_IER_RECEIVE))
    {
        return MODEL_IIR_NOTHING;
    }
    if (model->arrived >= TRIGGER)
    {
        return MODEL_IIR_RECEIVE;
    }

    return model->waited ? MODEL_IIR_WAITED : MODEL_IIR_NOTHING;
}

/**
 * model_cause() - The IIR is read: the most urgent cause that is let through.
 * @model: the UART
 *
 * Return: the cause; reading "transmit FIFO empty" takes it back.
 */
static ULONG model_cause(struct Model *model)
{
    ULONG cause = model_receive_cause(model);

    if (model->noise != 0)
    {
        model->noise--;
        return MODEL_IIR_MODEM;
    }
    if (cause == MODEL_IIR_NOTHING && (model->enabled & MODEL_IER_EMPTY) && model->emptied)
    {
        model->emptied = FALSE;
        return MODEL_IIR_EMPTY;
    }

    return cause;
}

/**
 * model_status() - The LSR is read: its error bits are cleared.
 * @model: the UART
 *
 * Return: the line status.
 */
static ULONG model_status(struct Model *model)
{
    ULONG status = model->lost;

    model->lost = 0;
    if (model->arrived != 0)
    {
        status |= MODEL_LSR_READY | model->errors[0];
        model->errors[0] = 0;
    }
    if (model->leaving == 0)
    {
        status |= MODEL_LSR_EMPTY | (model->quiet ? MODEL_LSR_QUIET : 0);
    }

    return status;
}

/**
 * model_read() - The back end reads a register.
 * @address: its address
 *
 * Return: its value, 0 for a register the model does not have.
 */
static ULONG model_read(const volatile void *address)
{
    struct Model *model = &program.model;

    switch ((ULONG)((const volatile UBYTE *)address - model->registers) / STRIDE)
    {
    case MODEL_DATA:
        return model_take(model);
    case MODEL_IER:
        return model->enabled;
    case MODEL_IIR:
        return model_cause(model) | MODEL_IIR_FIFOS;
    case MODEL_LSR:
        return model_status(model);
    default:
        return 0;
    }
}

/**
 * model_send() - An octet is written to the transmit FIFO.
 * @model: the UART
 * @octet: the octet; one that finds the FIFO full is lost
 */
static void model_send(struct Model *model, ULONG octet)
{
    if (model->leaving < FIFO && program.outLength + HEX_PER_OCTET < sizeof(program.out))
    {
        model->leaving++;
        model->emptied = FALSE;
        model->quiet = FALSE;
        program.outLength += (ULONG)sprintf(program.out + program.outLength, "%02lx", (unsigned long)octet);
    }
}

/**
 * model_set_divisor() - An octet of the divisor is written.
 * @model: the UART
 * @number: MODEL_DATA for the low octet, MODEL_IER for the high one
 * @value: the octet
 */
static void model_set_divisor(struct Model *model, ULONG number, ULONG value)
{
    ULONG shift = number == MODEL_IER ? DIVISOR_HIGH : 0;

    model->divisor = (model->divisor & ~((ULONG)OCTET_MASK << shift)) | value << shift;
    model->enabled = 0;
}

/**
 * model_control_fifos() - The FCR is written.
 * @model: the UART
 * @value: its value
 */
static void model_control_fifos(struct Model *model, ULONG value)
{
    if (value & MODEL_FCR_CLEAR_IN)
    {
        model->arrived = 0;
        model->waited = FALSE;
    }
    if (value & MODEL_FCR_CLEAR_OUT)
    {
        model->leaving = 0;
    }
}

/**
 * model_write() - The back end writes a register.
 * @value: what it writes
 * @address: the register's address
 */
static void model_write(ULONG value, volatile void *address)
{
    struct Model *model = &program.model;
    ULONG number = (ULONG)((volatile UBYTE *)address - model->registers) / STRIDE;

    if (number <= MODEL_IER && (model->format & MODEL_LCR_DIVISOR))
    {
        model_set_divisor(model, number, value);
        return;
    }
    switch (number)
    {
    case MODEL_DATA:
        model_send(model, value);
        break;
    case MODEL_IER:
        /* Letting the cause through with the FIFO empty raises it */
        model->emptied = (BOOL)(model->emptied || ((value & ~model->enabled & MODEL_IER_EMPTY) && model->leaving == 0));
        model->enabled = value;
        break;
    case MODEL_IIR:
        model_control_fifos(model, value);
        break;
    case MODEL_LCR:
        model->format = value;
        break;
    case MODEL_MCR:
        model->modem = value;
        break;
    default:
        break;
    }
}

/**
 * step_line() - Set the line.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <baud>,<flags>
 *
 * Return: FALSE for operands that do not read.
 */
static BOOL step_line(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG values[2];

    (void)prefix;
    if (!logic_numbers(operands, values, LOGIC_COUNT_OF(values)) || values[0] == 0)
    {
        return FALSE;
    }
    uartNs16550.line(&state->uart, values[0], (UWORD)values[1]);

    return TRUE;
}

/**
 * step_hold() - Keep the far end from sending, or let it.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: 1 or 0
 *
 * Return: FALSE for operands that are neither.
 */
static BOOL step_hold(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG held = 0;

    (void)prefix;
    if (!logic_numbers(operands, &held, 1) || held > 1)
    {
        return FALSE;
    }
    uartNs16550.hold(&state->uart, (BOOL)held);

    return TRUE;
}

/**
 * step_send() - Send a buffer.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: its length
 *
 * Return: FALSE for a length that does not read or fit.
 */
static BOOL step_send(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    ULONG count = 0;

    if (!logic_numbers(operands, &count, 1) || count > sizeof(state->sending))
    {
        return FALSE;
    }
    for (ULONG index = 0; index < count; index++)
    {
        state->sending[index] = (UBYTE)index;
    }
    logic_print_flag(prefix, ".sent", uartNs16550.send(&state->uart, state->sending, count));

    return TRUE;
}

/**
 * step_service() - Service the interrupt.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: how many octets may be received
 *
 * Return: FALSE for a number that does not read or is too large.
 */
static BOOL step_service(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;
    UBYTE received[FIFO];
    char text[FIFO * HEX_PER_OCTET + 1u] = "";
    ULONG room = 0;
    ULONG count = 0;

    if (!logic_numbers(operands, &room, 1) || room > sizeof(received))
    {
        return FALSE;
    }
    logic_print_number(prefix, ".events", uartNs16550.service(&state->uart, received, room, &count));
    for (ULONG index = 0; index < count; index++)
    {
        sprintf(text + index * HEX_PER_OCTET, "%02x", received[index]);
    }
    logic_print_text(prefix, ".received", text);

    return TRUE;
}

/**
 * step_idle() - Ask whether everything has left the line.
 * @context: the program
 * @prefix: the step's prefix
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_idle(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)operands;
    logic_print_flag(prefix, ".idle", uartNs16550.idle(&state->uart));

    return TRUE;
}

/**
 * step_stop() - Stop the UART.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_stop(void *context, const char *prefix, const char *operands)
{
    struct Program *state = context;

    (void)prefix;
    (void)operands;
    uartNs16550.stop(&state->uart);

    return TRUE;
}

/**
 * step_arrive() - An octet arrives.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: <octet>,<errors>
 *
 * Return: FALSE for operands that do not read, or with the FIFO full.
 */
static BOOL step_arrive(void *context, const char *prefix, const char *operands)
{
    struct Model *model = &((struct Program *)context)->model;
    ULONG values[2];

    (void)prefix;
    if (!logic_numbers(operands, values, LOGIC_COUNT_OF(values)) || model->arrived == FIFO)
    {
        return FALSE;
    }
    model->octets[model->arrived] = (UBYTE)values[0];
    model->errors[model->arrived] = (UBYTE)values[1];
    model->arrived++;

    return TRUE;
}

/**
 * step_lost() - An octet was lost.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_lost(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    (void)operands;
    ((struct Program *)context)->model.lost = MODEL_LSR_LOST;

    return TRUE;
}

/**
 * step_waited() - The receive time-out comes.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_waited(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    (void)operands;
    ((struct Program *)context)->model.waited = TRUE;

    return TRUE;
}

/**
 * step_emptied() - The transmit FIFO has emptied.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_emptied(void *context, const char *prefix, const char *operands)
{
    struct Model *model = &((struct Program *)context)->model;

    (void)prefix;
    (void)operands;
    model->leaving = 0;
    model->emptied = TRUE;

    return TRUE;
}

/**
 * step_quiet() - The last octet has left the line.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: unused
 *
 * Return: TRUE.
 */
static BOOL step_quiet(void *context, const char *prefix, const char *operands)
{
    (void)prefix;
    (void)operands;
    ((struct Program *)context)->model.quiet = TRUE;

    return TRUE;
}

/**
 * step_noise() - A modem line changes again and again.
 * @context: the program
 * @prefix: the step's prefix, unused
 * @operands: how many reads of the IIR say so
 *
 * Return: FALSE for a number that does not read.
 */
static BOOL step_noise(void *context, const char *prefix, const char *operands)
{
    (void)prefix;

    return logic_numbers(operands, &((struct Program *)context)->model.noise, 1);
}

/**
 * print_state() - Print what the step did to the UART.
 * @context: the program
 * @prefix: the step's prefix
 */
static void print_state(const void *context, const char *prefix)
{
    const struct Program *state = context;

    logic_print_text(prefix, ".out", state->out);
    logic_print_number(prefix, ".reads", state->reads);
    logic_print_number(prefix, ".divisor", state->model.divisor);
    logic_print_number(prefix, ".format", state->model.format);
    logic_print_number(prefix, ".modem", state->model.modem);
    logic_print_number(prefix, ".enabled", state->model.enabled);
    program.out[0] = '\0';
    program.outLength = 0;
    program.reads = 0;
}

static const struct LogicStep steps[] = {
    {"line", step_line},     {"hold", step_hold},       {"send", step_send},     {"service", step_service},
    {"idle", step_idle},     {"stop", step_stop},       {"arrive", step_arrive}, {"lost", step_lost},
    {"waited", step_waited}, {"emptied", step_emptied}, {"quiet", step_quiet},   {"noise", step_noise},
};

static const struct LogicProgram uartProgram = {"uart", steps, LOGIC_COUNT_OF(steps), print_state};

/**
 * main() - Run the script.
 * @argc: how many arguments
 * @argv: the steps
 *
 * Return: logic_main()'s.
 */
int main(int argc, char **argv)
{
    program.uart = (struct Uart){
        .ops = &uartNs16550,
        .registers = program.model.registers,
        .clock = CLOCK,
        .held = TRUE,
    };

    return logic_main(&uartProgram, &program, argc, argv);
}
