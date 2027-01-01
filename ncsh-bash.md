# Setting up ncsh-bash

ncsh-bash adds ncsh's line editor to bash: suggestions from your history as you type, a list of completions on Tab, and `z` to jump to directories. Bash stays your shell and runs every command.

## Requirements

* Linux (WSL works)
* bash 4.4 or newer (`bash --version`)
* git, make, and gcc 13+ or clang 19+

``` sh
# ubuntu/debian
sudo apt install git make gcc
```

For git branches and command options on Tab, bash needs its own completions: `sudo apt install bash-completion`.

## Install

``` sh
git clone https://github.com/a-eski/ncsh.git
cd ncsh
git clone https://github.com/a-eski/ttyio.git src/ttyio

make ncsh_bash # with clang: make ncsh_bash CC=clang-19
mkdir -p ~/.local/bin
make install_bash DESTDIR=~/.local/bin
```

Build it on the computer that runs it: it's compiled for that CPU.

Then add this to the end of `~/.bashrc`:

``` sh
[ -x ~/.local/bin/ncsh-bash ] && eval "$(~/.local/bin/ncsh-bash init bash)"
```

Open a new terminal. Run a command, type its first letters again, and the rest shows up after the cursor.

### If you use zoxide

Both define `z`, and the last one in `~/.bashrc` wins. Put the ncsh-bash line above zoxide's to keep zoxide's `z`.

### Start with your bash history

Suggestions come from ncsh's own history, which starts empty. To copy your bash history into it, once:

``` sh
mkdir -p ~/.config/ncsh
grep -av '^#[0-9]' ~/.bash_history >> ~/.config/ncsh/ncsh_history
```

## Keys

| Key | What it does |
| --- | --- |
| Right, End | accept the suggestion |
| Ctrl-Right | accept its next word |
| Tab | complete, or open the list. In the list: next one ([can be changed](#tab-accepts-the-suggestion)) |
| Arrows, Shift-Tab | move in the list |
| Enter | keep the choice from the list, press it again to run the line |
| Escape | close the list, back to what you typed |
| Up, Down | history |
| Ctrl-R | search history |
| Alt-. | last argument of the previous command |

`z name` changes to the directory you've used that matches `name`.

## Options

### Tab accepts the suggestion

By default Tab completes, and Right or End accepts the suggestion. To accept it with Tab too, add this to `~/.bashrc`:

``` sh
NCSH_TAB=accept
```

Then open a new terminal.

| Key | What it does with `NCSH_TAB=accept` |
| --- | --- |
| Tab | same as Right: accept the suggestion, or move the cursor right |
| Tab Tab | complete what you typed, or open the list |
| Tab in the list | next one, as before |

* The second Tab has to come within half a second. It takes back what the first one accepted.
* When the first Tab had nothing to do (no suggestion, cursor at the end of the line), the second can come at any time.
* To try it in one shell, type the line at the prompt. `unset NCSH_TAB` goes back.

### Others

* `NCSH_BASH_DISABLE=1`: back to bash's own line editor in this shell. `unset NCSH_BASH_DISABLE` turns ncsh-bash on again.
* `NCSH_BASH_NO_READLINE=1`, set above the line in `~/.bashrc`: only add `z`.

## Update

``` sh
cd ncsh
git pull
git -C src/ttyio pull
make -B ncsh_bash
make install_bash DESTDIR=~/.local/bin
```

Then open a new terminal.

## Uninstall

Remove the line from `~/.bashrc`, open a new terminal, and delete `~/.local/bin/ncsh-bash`. Its history and `z` database are in `~/.config/ncsh` (ncsh uses them too).

## Problems

* **`ttyio.h: No such file or directory` when building**: `src/ttyio` is missing, see the second `git clone` above.
* **Nothing changed in a new terminal**: run `~/.local/bin/ncsh-bash init bash | head -1`. If it prints a line, check that `~/.bashrc` is loaded: login shells only read it when `~/.bash_profile` or `~/.profile` does.
* **Tab doesn't complete git branches**: install bash-completion, and check that `~/.bashrc` loads it above the ncsh-bash line.
* **A shell is stuck or broken**: start one without it with `bash --norc`.

What it doesn't do like bash is in [README.md](README.md#using-ncsh-from-bash-ncsh-bash), open issues are in [development/KNOWN_ISSUES.md](development/KNOWN_ISSUES.md).
