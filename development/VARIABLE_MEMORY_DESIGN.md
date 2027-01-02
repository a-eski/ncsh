# Design: memory for shell variables

Status: phases 1 to 4 are implemented. Phase 5 (functions, traps and aliases) isn't. "As built" lists where the code
differs from this design.

## As built

- **Lists in `${a[@]...}`** aren't looked up element by element. A pattern, replacement or offset is expanded once, before the
  first element is used, so looking up the whole list again after that is enough (`ref_list_load`).
- **Single values** are copied before a pattern or offset is expanded, for every operator (`ref_get_copy`).
- **Word splitting** needs no copy of `IFS`: it starts after all expansion is done. `read` does, `IFS` can be one of its
  names.
- **`unset 'a[i]'` and `test -v 'a[i]'`** also held an array while evaluating the subscript.
- **`NAME=(...)`**: negative subscripts count from the new array, not the old one, like bash.
- **A new local ignores the type of the outer variable**: `local m=(...)` is an indexed array even when `m` is
  associative outside.
- **Array elements** have no spare capacity, only strings do: `a[0]+=x` copies the element.
- **The table is freed at exit in every build**, not only in debug builds.

Time for 1,000,000 iterations of `((i++))`: 0.69 s, the same as before. Peak memory for 3,000,000: 2 MB.

The rest of this document is the design as it was reviewed, in the present tense of that time.

## Problem

`Shell.arena` is a 16 MB bump arena that lives as long as the shell. Everything that's reassigned while the shell runs is
copied into it, and the old copy is never freed. When it's full, `arena_malloc` calls `abort()`. At the prompt that ends
the session: jobs, unsaved history and all.

| Script | bash | ncsh |
| --- | --- | --- |
| `s=; for i in $(seq 7000); do s+=x; done` | works | aborts: `+=` copies about 24 MB in total |
| `i=0; while ((i<3000000)); do ((i++)); done` | works | aborts |
| `for i in $(seq 200000); do set -- a b c; done` | works | aborts |
| `x=$(head -c 20000000 /dev/zero \| tr '\0' a)` | works | aborts: larger than the 16 MB **scratch** arena |
| 600 different variables | works | exits with status 1 and no message: `Vars` has 512 slots |

Saved values are also shared by pointer, which gives wrong results without an error:

| Script | bash | ncsh |
| --- | --- | --- |
| `a=(1); f(){ local a+=(9); }; f; echo "${a[@]}"` | `1` | `1 9`: the caller's array changed |
| `a=(1 2); a=9 true; echo "${a[@]}"` | `1 2` | `9 2`: the prefix assignment is permanent |

`var_save` copies the `Var`, but for an array that's only the pointer to the same `Array`.

## Goals

- Memory use follows what the variables hold now, not every value they ever had.
- No fixed number of variables. No fixed size for a value or a command's expansions, other than memory.
- `local` and `NAME=value cmd` restore exactly what was there.
- Speed stays where it is: 1,000,000 iterations of `((i++))` take 0.69 s now (bash: 0.59 s).

Not goals: replacing arenas for lexing, parsing and expansion, where they work well. Autocompletions, the z database and
config also stay in `Shell.arena`: they grow with use, not with loops.

## Decision

1. **Variables own their values on the heap** (`malloc`/`free`), freed when they're replaced.
2. **The table grows**, with entries whose address never changes.
3. **Saving a variable moves it** out of the table instead of sharing it.
4. **The arenas reserve a large address range** and use memory only as it's touched.

### Alternatives

| | Reclaims | ASan finds mistakes | Notes |
| --- | --- | --- | --- |
| `malloc`/`free` per value (chosen) | yes | yes | 1M malloc/free pairs of a small value: about 6 ms |
| Free lists in the arena | yes, but fragments | no | Reused memory looks valid to ASan, so stale pointers go unnoticed |
| Compact the arena when it's full | yes | no | Every pointer to a value has to be found and updated |
| Only a larger arena | no | - | Delays the crash. Useful as a first step, see phase 1 |

Finding mistakes matters most here: the risk in this change is a stale pointer, and the debug build that `make check` uses
already has ASan.

## Ownership

One rule: **a value belongs to exactly one place**, a table entry, an array element, or a saved variable. Assigning copies
the bytes in, so callers keep passing scratch memory as they do now.

```c
typedef struct {
    char* name;       // owned
    size_t name_len;
    uint64_t hash;
    Var var;          // owns its string, Array or Assoc
} Var_Entry;

typedef struct {
    Var_Entry** slots; // open addressing, a power of 2, at most 3/4 full
    size_t capacity;
    size_t count;
} Vars;
```

(Since then the table itself moved to `src/hash.c`, which the environment, associative arrays and `hash` use too. `Vars`
keeps a `Var*` for each name in it.)

Entries are allocated one by one, so growing the table moves the pointers in `slots` and not the entries. `Var*` stays
valid while other variables are added.

`unset` frees the value and keeps the entry as `V_EMPTY`, as now, so probing isn't broken. Growing drops empty entries. An
entry that's `readonly` without a value has to survive, and so does one with a future `exported` flag (`export X; X=1`).

### API

```c
void var_clear(Var* var);              // free the value, the variable becomes V_EMPTY
Var  var_take(Var* var);               // move the value out, leaves V_EMPTY
void var_put(Var* var, Var value);     // free the old value, move value in
void array_free(Array* a);
void assoc_free(Assoc* m);
```

`array_set`, `assoc_set` and the others lose their `Arena*` parameter: the shell's arrays are always on the heap.
`array_lookup` in `word.c` builds a temporary `PIPESTATUS` array in scratch with `array_set`. It has to fill the struct
directly, or it would leak.

For `s+=x` in a loop, strings get a capacity that doubles, and an append happens in place when it fits. That also makes the
loop linear instead of quadratic. The appended text is always in scratch, so it can't overlap.

## Borrowed pointers

This is the main risk. `vars_get`, `param_get`, `ref_get`, `array_get` and `ifs_get` return pointers to the stored value.
With the arena they stay readable forever. With `free` they're only valid until the variable changes, and expansion can
change variables: `${x:=v}`, `$((x=1))`.

**Rule: a borrowed value is used up before anything else is evaluated. Code that evaluates in between copies it to scratch
first.**

Places found that break the rule today:

| Place | Example | Change |
| --- | --- | --- |
| `arith_var_get_sub`: evaluates a variable's own text | `x="x=5"; echo $((x))` | copy the text to scratch, unless it's a plain number |
| `${}` operators: hold `value` while expanding a pattern, word or offset | `x=ab; echo ${x/a/$((x=1))}` | copy when the operator has a word. Also wrong today: bash prints `1b`, ncsh `1` |
| `ref.values`, `ref.idx`, `ref.keys` for `${a[@]...}` | `${a[@]/1/$((a[1]=9))}` | see below |
| `ifs_get` during word splitting | `$x${IFS:=:}` | copy once per word |
| `xtrace`: expands `PS4` from its stored text | `PS4='$((PS4=1))+ '` | copy |
| `exec_assign` with `+=`: holds `old` | `x+=y` | safe today, keep the expansion before the lookup |

For lists, bash sees changes made during the expansion: with `a=(1 2 3)`, `"${a[@]/1/$((a[1]=9))}"` gives `9 9 3` in both
shells. Copying the list first would give `9 2 3`. So a list with an operator that evaluates a word looks up each element
again by position, and copies that element. Lists without one are pushed straight away and need no copy.

`$1` in a function is already safe: `f(){ x=new; echo "$1"; }; x=old; f "$x"` prints `old`, because expanded words are
copies in scratch.

## Saving and restoring

`var_save` becomes a move: the value goes from the table to the `Saved_Var`, and the table entry is empty. Restoring moves
it back and frees what the function left there. Nothing is shared, so both bugs above go away.

Moving changes the order of work. `local x=$x-in` must read the old `x`, so the new value has to be expanded **before** the
move. `exec_assign` does both steps now, and is split:

1. `assign_expand`: expand names, subscripts and values into scratch, without changing any variable
2. `assign_store`: change the variable

`local` then runs expand, save, store. An append after the move starts from nothing, which is what bash does:
`x=a; f(){ local x+=b; echo $x; }` prints `b` (ncsh prints `ab` today).

Subscripts with side effects, like `a[i++]=v`, are evaluated once, in `assign_expand`. A negative subscript needs the
array's current size, so it's resolved in `assign_store`.

`Saved_Var` itself, with its name and environment value, is allocated on the heap and freed by `vars_restore_to`. It can't be
in scratch: `local` runs in a deeper call than the function whose scratch it would need. Today each call of a function with
a `local` leaks one.

## Positional parameters

- `set --` allocates one heap block for the new parameters. `Shell.params_owned` points to it, and the next `set --` frees it.
- `shift` only moves `params`, so the start of the block has to be kept separately.
- `exec_call` and `source` save and restore `params`: they save `params_owned` too, and free what a `set --` in the function
  allocated.
- `for x; do set -- ...; done` iterates `sh->params` directly. The loop has to copy the list of parameters to scratch, or
  `set --` in its body would free what it's reading.

## Arenas

`arena_init` reserves its memory with `mmap(PROT_READ | PROT_WRITE, MAP_NORESERVE)` instead of `malloc`: 256 MB for the
shell arena, 4 GB for scratch. Pages take memory only once they're touched, and arenas are still a `start` and an `end`
that can be passed by value.

Measured on Linux 6.18: reserving 4 GB takes 0.002 ms and no memory.

- If the reservation fails (`ulimit -v`, strict overcommit), halve the size and try again, down to today's 16 MB.
- Memory used by one large command would stay in use. Before each prompt, scratch pages beyond the first few MB are given
  back with `madvise(MADV_DONTNEED)`. In a test, 64 MB of it went back to the system.
- Scratch is reset for each command, so it isn't a leak, however large it is.

Running out of memory still ends the shell. Returning to the prompt instead would need `longjmp` over open redirections,
blocked signals and half-changed variables. It isn't part of this design.

## Phases

Each is a pull request of its own, and `make check` passes after each.

1. **Arenas on `mmap`.** Small, and makes the crash far less likely: 16 to 256 MB of assignments, and values larger than
   16 MB work. The leak is still there.
2. **Separate expansion from storing.** Split `exec_assign`, and fix the borrowed pointers listed above. Still on
   the arena, and the only change in behavior is `${x/a/$((x=1))}`. This is the part to review most carefully.
3. **Variables on the heap.** `Vars` with stable entries, owned values, `var_save` as a move. Fixes the leak, the 512
   limit and the two wrong results.
4. **Positional parameters.**
5. Optional: function bodies, traps and aliases. They leak only when they're redefined, which is rare in a loop. One heap
   block per function body would do.

Phases 2 and 3 are separate so that a bug in the borrowing rules shows up in a small change.

## Tests

- Compare tests for the examples in this document, including each row of the borrowed pointers table.
- A stale pointer fails under ASan only if a test takes that path, so each row needs a test that changes the variable
  during the expansion. Add assignments inside expansions to the `expand_fuzz` corpus.
- Memory: run 3,000,000 iterations of an assignment, `local`, `+=`, array element and `set --` loop, and check that the
  peak resident memory stays below a limit.
- Unit tests for table growth: 10,000 variables, unset and set again, `readonly` without a value.
- `make check` leaks: LeakSanitizer reports variables that are still set at exit. Free the table in `cleanup` in debug
  builds, or the reports hide real leaks.
- Time the loops from "Goals" before and after phase 3. More than 10% slower needs another look, for example at keeping
  short values inside `Var`.

## Risks

- **A borrowed pointer that isn't in the table.** Most likely in code added later. The rule goes in `vars.h` next to the
  getters.
- **`setenv`.** Assigning an exported variable in a loop also calls `setenv`, and glibc may keep the old strings. Fixing
  that means building the environment when a program starts, which fits the `exported` flag. Not part of this design.
- **Forked children** copy the heap and never free it before they exit. That's fine, they're short.

## Decided in the review

1. 256 MB / 4 GB is the reservation. Tools that show virtual memory (`VIRT` in `top`) show about 4 GB for ncsh.
2. The phases are commits on one branch instead of a pull request each.
3. `V_NUM` is removed, nothing created it any more.
