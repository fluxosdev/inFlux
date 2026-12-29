# inFlux

A small Unix-like operating system for x86-64, written from scratch in C and assembly. It boots
in QEMU through the [Limine](https://github.com/limine-bootloader/limine) bootloader and runs
programs in user mode, with a shell that has pipes and background jobs.

It is a hobby project for learning how an operating system works, not something to rely on. All
files are kept in memory and are gone after a restart.

> [!NOTE]
> **This whole project is vibecoded.** The code, the tests and this README were written by
> [Claude](https://claude.com/claude-code), Anthropic's AI, following instructions from a human.
> It has been tested in QEMU, but expect mistakes, and don't take it as a reference for how things
> should be done.

```
influx / % ls /bin | grep s | head -n 3
ls
sh
sleep
influx / % echo one two > notes; wc notes
      1       2       8 notes
influx / % sleep 100 | cat &
[1] 9
influx / % jobs
[1]  + running    sleep 100 | cat
influx / % kill %1
```

## Getting started

On Ubuntu or Debian, install the tools, then build and boot it:

```sh
sudo apt install build-essential git nasm xorriso qemu-system-x86
make run
```

The first build needs an internet connection, because it downloads Limine. After three seconds
in the boot menu, inFlux starts. Type in the QEMU window; the terminal only shows a copy of the
output. `help` lists all commands.

| Command | What it does |
| --- | --- |
| `make` | build the bootable image, `build/influx.iso` |
| `make run` | boot it in QEMU |
| `make run QEMU_EXTRA="-accel kvm"` | the same, but faster, if your computer supports KVM |
| `make run-uefi` | boot it through UEFI (needs the package `ovmf`) |
| `make debug` | wait for GDB to connect before booting |
| `make clean` | remove everything that was built |
| `make distclean` | also remove the downloaded Limine files |

To build with a cross compiler, set its prefix, such as `make CROSS_COMPILE=x86_64-elf-`.

## What it can do

**Kernel**
- Lives in the higher half of the address space, with separate permissions for code, constants
  and data
- Manages memory with a bitmap of page frames, 4-level page tables and a heap (`kmalloc`,
  `kfree`)
- Switches between threads every 10 ms, round-robin, and has spinlocks, mutexes and wait queues
- Shows registers and a backtrace when it crashes

**Programs and files**
- Programs are ELF files that run in ring 3, each in its own address space, and talk to the
  kernel through 23 system calls
- New processes are started with `spawn` instead of `fork` and `exec`
- A virtual file system with files and directories in memory, filled from an archive at boot
- Pipes and process groups

**Shell**
- Pipes (`a | b`), background jobs (`a &`, `jobs`, `fg`, `kill`) and redirection (`<`, `>`,
  `>>`, `2>`)
- Line editing, history, quoting, scripts, and Ctrl-C to stop a program
- Commands: `cat`, `clear`, `cp`, `echo`, `grep`, `head`, `hello`, `ls`, `mkdir`, `mv`, `pwd`,
  `rm`, `rmdir`, `sleep`, `touch`, `wc`

**Not there (yet)**
- Storage on disk, networking, or more than one processor
- `&&`, `||`, `2>&1`, wildcards such as `*`, variables, and pausing a program with Ctrl-Z
- Keyboard layouts other than US

## Adding a program

Every `user/bin/<name>.c` becomes the command `<name>`. For example, `user/bin/greet.c`:

```c
#include <influx.h>

int main(int argc, char **argv)
{
    printf("Hello, %s!\n", argc > 1 ? argv[1] : "world");
    return 0;
}
```

After the next `make run`, `greet reader` prints `Hello, reader!`. There is no standard C
library; [influx.h](user/include/influx.h) describes what programs can use instead. Files placed
in `initramfs/` appear in the root directory of the running system.

## Testing

The boot menu has self-tests for memory, the scheduler, the file system and user space. Each one
prints `all passed` and then goes on to the shell. The crash tests in the same menu make the
kernel fail on purpose, to show that it notices and reports it.

## Where things are

| Path | Contents |
| --- | --- |
| `src/arch/x86_64` | startup, interrupts, timer, context switch, entry into user mode |
| `src/mm` | page frames, page tables, heap, access to user memory |
| `src/proc` | threads, locks, processes, ELF loader, system calls |
| `src/fs` | virtual file system, in-memory file system, pipes |
| `src/drivers` | serial port, screen, keyboard, console |
| `src/kernel` | `kmain`, boot information, panics |
| `src/lib` | strings and formatted output |
| `src/abi` | what the kernel and programs share: system calls, error numbers, structures |
| `user/lib`, `user/include` | the library for programs |
| `user/bin` | the programs, with the shell in `user/bin/sh` |
| `initramfs` | other files for the root directory |
| `limine.conf` | the boot menu |

## License

inFlux is available under the [MIT license](LICENSE). Two parts come from others and keep their
own licenses:

- The console font in `src/drivers/font.c` is by Dmitry Bolkhovityanov, under the terms at the
  top of that file.
- Limine is downloaded during the build and is part of the finished image. If you pass on
  `build/influx.iso`, include its license, `third_party/limine/LICENSE`.
