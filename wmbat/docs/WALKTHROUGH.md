# wmbat: a walk through the source

`wmbat.c` is one C99 file of about 750 lines. This page reads it in the order the program runs, and
explains the C along the way: structs, pointers used as "out" parameters, who owns which memory, how a
file is read with system calls, and how an X11 program can sleep without using CPU. Function names are
used instead of line numbers, so the page stays correct when lines move. Open `wmbat.c` next to it.

The README explains *what* wmbat shows and *why* it behaves the way it does. This page explains *how
the code does it*.

## The shape of the file

The file is in three layers, top to bottom, and each layer only calls the ones above it:

| Layer | Functions | Touches |
|---|---|---|
| Battery model | `read_file`, `parse_number`, `read_battery`, `combine`, `scan`, `level_for` | files in `/sys` only |
| Drawing | `glyph`, `tile_new`, `tile_text`, `tile_render`, ... | an X pixmap |
| Program | `app_new`, `app_run`, `app_refresh`, `main` | the X server, signals, the clock |

Because the battery model never calls X, it can be tested without a display. That is a design choice
worth copying: keep the logic that can be wrong away from the plumbing that is hard to test.

## 1. Start-up: `main`

```c
static struct { const char *display; const char *dir; int windowed; int interval; const char *dump; }
    cfg = { NULL, POWER_SUPPLY_DIR, 0, 5, NULL };
```

`cfg` is one global struct holding the options. `static` at file level means "visible only inside this
file", not "unchanging". The initializer gives the defaults in the order of the fields: no display
name, the real sysfs directory, not windowed, 5 seconds, no dump.

`main` walks `argv` and overwrites fields of `cfg`. Two helpers do the checking:

- `opt_arg(argc, argv, &i)` takes `&i`, the *address* of the loop counter, so it can advance the
  caller's `i` past the option's argument (`argv[++*i]`). Passing `i` itself would give the function
  a copy, and the loop would then treat the argument as the next option.
- `opt_num` uses `strtol` with its `end` pointer. `strtol` stops at the first non-digit and stores
  where it stopped in `end`. `end == v` means "no digits at all"; `*end != 0` means "junk after the
  number" (`-i 5x`). `errno` catches overflow. All three must be checked: `atoi` would quietly turn
  `5x` into 5 and `x` into 0.

Then it installs signal handlers. `on_sig` only sets `quit_flag`, a `volatile sig_atomic_t`. A signal
can arrive between any two machine instructions, so a handler should do almost nothing. Setting a flag
of that type is one of the few things that is always safe. `volatile` tells the compiler that the value can
change behind its back, so the main loop really re-reads it. `SA_RESTART` is deliberately *not* set,
so a signal interrupts `poll()` and the loop notices `quit_flag` at once.

## 2. Reading the battery: the model layer

### `read_file`: system calls, and leaving room for the terminator

```c
int fd = open(path, O_RDONLY | O_CLOEXEC);
ssize_t got = read(fd, buf, n - 1);
close(fd);
...
buf[got] = 0;
```

This uses the POSIX calls `open`/`read`/`close` directly instead of `fopen`/`fgets`. sysfs files are
tiny, and this avoids `FILE` buffering. Two details matter:

- `read` is given `n - 1`, not `n`. A C string must end with a `0` byte, and that byte needs a place.
  If `read` were allowed to fill all `n` bytes, `buf[got] = 0` would write one byte past the end of the
  array: a classic off-by-one buffer overflow.
- `read` returns `ssize_t` (signed). `-1` means error, so `got` is checked before it is used as an index.

The function returns `-1` for "could not read". Its callers treat that as "no data", never as zero.

### `parse_number`: refusing what it does not understand

It accepts only digits, and builds the number one digit at a time (`v = v * 10 + digit`). After every
step it checks `v > MAX_VALUE` (10^12). That guard matters later. `combine` adds up to 16 batteries
and multiplies by 100, so the largest possible value is about 1.6 × 10^15, far below the
9.2 × 10^18 that `long long` can hold. Signed overflow in C is *undefined behaviour*: the compiler may
assume it never happens, so you prevent it rather than detect it after the fact.

### Structs, and pointers as "out" parameters

```c
typedef struct { long long energy_now, energy_full, charge_now, charge_full; int capacity; ChargeState state; } Battery;
static int read_battery(const char *dir, Battery *b);
static void scan(const char *root, Reading *r);
```

`typedef struct { ... } Battery;` lets you write `Battery` instead of `struct something`. A C function
can return only one value, so functions that produce a whole record take a **pointer to the caller's
struct** and fill it in: `read_battery(dir, &bats[nb])`. Inside, `b->energy_now` means
`(*b).energy_now`, "the field of the struct that `b` points to". No memory is allocated. `bats` is an
array on `scan`'s stack, and `read_battery` writes straight into one element of it.

`const char *dir` promises the function will not modify the string. The compiler enforces that.

`-1` is used throughout as "not there or not valid", which is why the fields are signed even though a
real energy value is never negative.

### `scan`: walking a directory

`opendir` / `readdir` / `closedir` list `/sys/class/power_supply`. For each entry, `scan` reads `type`
and keeps going only for `Battery`, `Mains` or `USB*`. The rules are written as early `continue`s
(skip peripherals, skip empty bays), which keeps the loop flat and readable.

Notice how errors are *counted* (`bad++`), not ignored. After the loop, any `bad` makes the whole
reading `AV_NODATA`. That implements the README rule "a wrong number is worse than none".

`snprintf(...) >= (int)sizeof dir` checks for truncation. `snprintf` returns the length it *wanted* to
write. If that is not smaller than the buffer, the path was cut off and must not be used.

### `combine`: integer arithmetic that rounds instead of truncating

```c
pct = (int)((100 * now + full / 2) / full);
```

Integer division in C throws the remainder away (truncates toward zero), so `100 * 399 / 1000` is 39,
not 39.9. Adding half the divisor first turns truncation into rounding to the nearest: 39.9 becomes
40. That decides the colour at a boundary, so it matters. Dividing by `full` is safe because a battery
only counts if `energy_full > 0` (or `charge_full > 0`).

`level_for(pct)` then picks the colour from the *same rounded integer* that is printed, so the number
and the colour can never disagree.

## 3. Drawing: the `Tile`, and who frees what

```c
Tile *t = calloc(1, sizeof *t);
t->pm = XCreatePixmap(...);  t->gc = XCreateGC(...);  XAllocColor(...)   /* in tile_new */
...
XFreeColors(...); XFreePixmap(...); XFreeGC(...); free(t);                /* in tile_destroy */
```

`calloc` allocates zeroed memory on the heap. `sizeof *t` (the size of what `t` points to) stays
correct even if the type of `t` changes later. Every resource made in `tile_new` has exactly one
matching release in `tile_destroy`, in the reverse role: X pixmaps, GCs and colours live in the *X
server*, not in this process, so `free` alone would leak them there. The rule to take away: **the
function that creates a thing has a partner that destroys it, and one owner calls both.** Here the
owner is `App`.

All drawing goes into an off-screen pixmap (`t->pm`). `app_present` then copies the finished picture
to the window with one `XCopyArea`, so the tile never flickers half-drawn.

## 4. The main loop: sleeping without using CPU

```c
while (!quit_flag) {
    while (XPending(a->dpy)) app_handle_event(a);
    if (now >= next) { app_refresh(a); next = now + cfg.interval * 1000LL; }
    XFlush(a->dpy);
    long long to = next - now_ms();
    if (to < 0) to = 0;                 /* a read that took long must not give poll() a negative timeout */
    struct pollfd pf = { xfd, POLLIN, 0 };
    poll(&pf, 1, (int)to);
}
```

An X client talks to the X server over a socket. `ConnectionNumber` gives that socket's file
descriptor. `poll` puts the process to sleep until *either* the socket has data (an X event, such as
the window needing a redraw) *or* the timeout runs out (time for the next battery read). While it
sleeps the process uses no CPU at all. Compare a loop that calls `sleep(5)`: it could not redraw an
uncovered window until the 5 seconds were up.

`now_ms` uses `CLOCK_MONOTONIC`, which never jumps when the wall clock is changed, so "every 5 seconds"
stays true across time-zone or NTP adjustments.

`app_refresh` redraws only when `reading_eq` says the reading changed. Most reads change nothing, so
most wake-ups end after reading a few small files.

## 5. How the unit tests reach `static` functions

The battery functions are `static`, so no other file can call them. The test gets around that
by including the whole source file:

```c
#define main wmbat_main
#include "../wmbat.c"
#undef main
```

`#include` pastes the file in, so the test and the program become one translation unit, and `static`
functions are visible. Renaming `main` with the preprocessor first stops the two `main` functions from
clashing. It is a small-project trick, not a general pattern, but it keeps the program one file
without exposing test-only functions.

## Try it yourself

Small, real exercises on this code. Do them on a branch, run `make unit` after each, and don't
commit them.

1. **Predict, then check.** By hand, work out what `combine` returns for two batteries: 10 Wh full at 9 Wh,
   and 50 Wh full at 5 Wh. Then add the case to `tests/parse_test.c` and run `make unit`.
2. **Break the rounding.** Remove `+ full / 2` in `combine`. Four checks in `tests/parse_test.c` fail.
   Find them and work out, for each, what the percentage was before and after. Put it back.
3. **Find the terminator.** In `read_file`, change `n - 1` to `n`. Write a test whose `status` file is
   64 bytes or longer and does **not** end in a newline (`printf '%064d' 0 > status`). Why must it have no
   newline for the bug to show? (Hint: read the trimming loop.) Build with `make asan`, which needs
   `sudo dnf install libasan libubsan` on Fedora, and see what AddressSanitizer reports. Without ASan the
   bug may stay silent, which is the point of the exercise.
4. **Read your own battery.** Unplug the charger and run `./wmbat -w`. Which arrow and word appear?
   Compare with `cat /sys/class/power_supply/BAT0/status`.
