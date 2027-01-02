# inFlux

A small Unix-like operating system for x86-64, written from scratch in C and assembly. It boots
in QEMU through the [Limine](https://github.com/limine-bootloader/limine) bootloader and runs
programs in user mode. It has a [desktop](#desktop) in the style of the 1990s, and a shell with
pipes and background jobs.

It is a hobby project for learning how an operating system works, not something to rely on. Files
are kept in memory and are gone after a restart, unless you put them on a [disk](#disks).

> [!NOTE]
> **This whole project is vibecoded.** The code, the tests and this README were written by
> [Claude](https://claude.com/claude-code), Anthropic's AI, following instructions from a human.
> OpenAI's ChatGPT Codex has also contributed to the project.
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
sudo apt install build-essential git nasm xorriso qemu-system-x86 dosfstools
make run
```

The first build needs an internet connection, because it downloads Limine. After three seconds
in the boot menu, inFlux starts with its desktop and a terminal window, where `help` lists all
commands. The terminal that you started QEMU from only shows the messages of the kernel.

| Command | What it does |
| --- | --- |
| `make` | build the bootable image, `build/influx.iso` |
| `make run` | boot it in QEMU, on a computer with two processors |
| `make run CPUS=4` | the same with another number of processors |
| `make run QEMU_EXTRA="-accel kvm"` | the same, but faster, if your computer supports KVM |
| `make run MACHINE=q35` | the same on a computer with SATA instead of IDE |
| `make run NVME=nvme.img` | the same with an NVMe disk as well |
| `make run USB=stick.img` | the same with a [USB stick](#usb) |
| `make run NIC=none` | the same without a [network](#network) |
| `make run SOUND=none` | the same without [sound](#sound) |
| `make run-uefi` | boot it through UEFI (needs the package `ovmf`) |
| `make run-disk`, `make run-disk-uefi` | start what has been [installed](#installing) on the disk, without the CD |
| `make debug` | wait for GDB to connect before booting |
| `make clean` | remove everything that was built, but not `disk.img` or other disks |
| `make distclean` | also remove the downloaded Limine files |

To build with a cross compiler, set its prefix, such as `make CROSS_COMPILE=x86_64-elf-`.

## Desktop

The dock in the bottom left corner has three buttons. The first one, with the logo of inFlux, opens
a menu with the programs, and to shut down or restart the computer. The others open the file manager
and a terminal. In the bottom right corner is a clock with the time and date, which QEMU is told to
take from your computer. Both are always above the windows.

A click with the right mouse button on the desktop opens a menu as well:

| | |
| --- | --- |
| **Terminal** | open another terminal window |
| **Files** | open the file manager |
| **Shut Down** | switch the computer off, which also ends QEMU |
| **Restart** | start it again |

Windows are moved by their title bar, resized by their edges and corners, and closed with the button
on the right. The one beside it maximizes a window, which then covers the whole screen above the
dock, and the same button gives it its old place and size again. Only windows that can be resized
have it. The third one minimizes a window: its program goes on, but all that is left of it
is a tile in the dock with a small picture and the title. A click on that brings it back. Closing a
terminal ends all programs in it. The mouse wheel, Page Up and Page Down
scroll back to what has left its screen, up to 1000 lines.

**The file manager** opens folders with a double click, runs programs and opens text files in the
editor. It starts in `/home`, the folder for your own files, as terminals do. The buttons at the top
go back, up, to `/home` and look for changes, and create, cut, copy, paste and delete; what they do
appears at the bottom. The right mouse button has a menu for the file under the pointer, where you
can also rename it, or for the folder, to open a terminal there. These keys work as well: the
arrows, Enter, Backspace to go up, Delete, and Ctrl-X, Ctrl-C and Ctrl-V. There is no trash, so what
is deleted is gone. A mounted [disk](#disks) has its own icon.

**The text editor** is in the menu of the dock. Long lines continue on the next row, which does not
change the file. A new text is saved in `/home` unless you give another folder. Text is selected
with the mouse, with a double click for a word, or with Shift and the arrow keys, Home, End, Page Up
or Page Down. Ctrl with the left and right arrows goes from word to word, and with Home and End to
the start and end of the text. The other keys are also in the tool bar, or in the menu of the right
mouse button:

| | |
| --- | --- |
| Ctrl-N, Ctrl-O, Ctrl-S | new text, open, save |
| Ctrl-Z, Ctrl-Y | undo, redo |
| Ctrl-X, Ctrl-C, Ctrl-V, Ctrl-A | cut, copy, paste, select all |
| Ctrl-F, Ctrl-G | find and replace, find the next one |
| Ctrl-R | read the file again |

Ctrl-F opens a panel at the bottom of the window. Tab goes from one field to the other. Enter finds
the next text, or in the second field, replaces the one that has been found and goes on to the next.
*Replace All* can be undone at once. Upper and lower case make no difference. Escape closes the
panel.

If another program changes the file, the editor notices within a few seconds and reads it again. If
you have changes of your own that are not saved, they stay, a message at the bottom tells you, and
there is a question before saving replaces the file.

A `*` in the title means that there are changes to save. There is a question before they are lost,
also when you shut down. If saving fails, for example because the disk is full, the old file is
still there. Files can have up to 4 MiB. Only ASCII characters can be typed and seen, but others,
which appear as boxes, stay as they are.

**Paint** is in the dock menu. You can also run `paint [picture]` from a terminal or choose
**Edit in Paint** from the file manager's picture menu. Draw with the pencil or brush, erase,
drag out a line or rectangle, fill an area, or pick a colour from the canvas. Click the current
colour swatch to enter a custom RGB colour. A new canvas is 640 × 400 pixels.

Ctrl-N opens a new canvas, Ctrl-O opens a picture, and Ctrl-S saves as PNG. Ctrl-Z and Ctrl-Y
undo and redo the last edit. Paint opens PNG, JPEG, GIF, WebP, and SVG pictures up to 16 MiB, with
up to 2048 pixels on either side and 1,048,576 pixels in total. It uses the first frame of an
animation and puts transparent pixels on white. Transparent PNGs and other imported formats
prompt for a PNG destination when saved.

**The web browser**, in the menu of the dock, shows pages with HTML and CSS: text, tables, lists,
forms, grids, floating, flexible and positioned boxes, and PNG, JPEG, GIF, WebP and SVG pictures,
also those that move. The address goes into the field at the top. Without `http://` in front of it,
the connection is [encrypted](#encryption), except to a number such as 10.0.2.2, to `localhost`, or
with a port. An address that starts with `/` is a file of inFlux, and the file manager opens pages
and pictures in the browser. The right mouse button copies the address of a link or opens it in
another window.

Text is selected with the mouse, and a double click selects a word. Ctrl-F opens a line at the bottom
for finding something: Enter or the down arrow goes to the next place, and the up arrow to the one
before. Everything on a page can be shown from 50 to 300 percent of its size.

The star adds a page to the bookmarks, or removes it. They are links in the file
`/home/bookmarks.html`, which the button beside the star opens, and which can also be changed with
the editor. Cookies, with which web sites remember that you have logged in, are kept in
`/home/.cookies.browser`, or in `/tmp` if they are only meant to last until the restart. The menu of
the right mouse button deletes them. Files that a page uses from other sites get none.

| | |
| --- | --- |
| Ctrl-L, Ctrl-R | enter an address, load the page again |
| Backspace, Escape | go back, stop loading |
| arrows, Space, Page Up, Page Down, Home, End | scroll |
| Tab | go to the next field of a form |
| Ctrl-A, Ctrl-C | select everything on the page, copy what is selected |
| Ctrl-C, Ctrl-X, Ctrl-V | copy or cut what is in the field, paste |
| Ctrl-F | find something on the page |
| +, -, 0 | make the page larger or smaller, and go back to its normal size, also with Ctrl |
| Ctrl-D, Ctrl-B | add the page to the bookmarks or remove it, show the bookmarks |

Pictures are loaded when they come close to what can be seen. A page can use as much memory as there
is, except for an eighth that is left for other programs. Before that, pictures that are far away
are forgotten, and loaded again when they are needed. Files of pages can have up to 8 MiB, and
those of pictures up to 16 MiB. External JavaScript files can have up to 32 MiB after decompression.

Pages can use JavaScript to change what is shown and to react to clicks and keys. HTTP and HTTPS
pages can make asynchronous requests with `fetch()` and `XMLHttpRequest`. Same-origin requests can
use cookies. Cross-origin requests are anonymous and require the server's CORS permission. Redirects
can follow URLs within the same origin. Request bodies can have up to 1 MiB, and text, JSON, and
binary response methods buffer up to 8 MiB. `fetch()` can also read larger responses a chunk at a
time with `response.body.getReader()`.

Scripts are stopped if they work for more than five seconds at once or need too much memory. What
goes wrong in them is written to the terminal that the browser was started from.
The menu of the right mouse button turns JavaScript off for a window. What pages keep with
`localStorage` is gone when the window is closed.

Run `browser --trace [address or file]` from an inFlux terminal to log document and resource loads,
HTTP failure stages, and script timings to standard error. For each page script, the trace reports
parsing, bytecode compilation, and execution separately. A dash means the phase was never reached.
The total also includes work such as setting up the source and running queued promise jobs. Trace
lines omit URL queries, fragments, and inline URL contents. The browser still prints its usual
JavaScript errors and console messages.

In place of pictures of other kinds, such as AVIF, there are their descriptions.

**Disks**, in the menu of the dock, lists all [disks](#disks) and partitions, and shows how the
selected one is divided and how full it is. The buttons, or the right mouse button, mount a disk on
a folder, open that in the file manager, unmount it, and format it with FAT32. A double click mounts
a disk, or opens it if it is mounted. *New* creates a partition in the selected free space, and
*Delete* removes one, both only while nothing on that disk is mounted. A disk without a partition
table gets one (GPT), which erases it. A new partition has to be formatted before it can be mounted.
There is always a question before anything is erased. What is plugged in or unplugged appears by
itself.

**About This PC**, at the top of the menu of the dock, shows the processor, memory, screen, disks,
network and sound of the computer, and how long it has been running.

**Install inFlux**, in the menu of the dock, puts inFlux on a hard disk or USB stick, so that it
starts without the CD and keeps your files. See [below](#installing).

**Settings**, in the menu of the dock, has a list on the left with these pages. Page Up and Page Down
go through them.

*Display* changes the [resolution](#the-resolution) of the screen, the size in which everything is
drawn, which is for screens with very small pixels, and the wallpaper or colour of the desktop.
*Anti-aliasing* smooths the letters, and with the size *Normal* also diagonal edges across the desktop
and its windows. It takes effect immediately and is on by default. *Tint* makes the grey of windows,
buttons and menus a bit warmer or cooler, and *Selection* is the colour of what is selected.
*Double* and *Triple* can only be chosen if windows still have enough room then, which takes
1280 x 960 or 1920 x 1440 pixels. *Choose...* shows the pictures in any folder, and what each looks
like as a wallpaper, which does not move. It is made to fill the screen, and what does not fit is cut
off. A click on a colour removes the wallpaper, and *Show the wallpaper* brings it back. A picture
on a disk that is not mounted cannot be shown, so after a restart there is just the colour, and it
is better to copy it to `/home` first.

*Network* shows the network cards and where they have their addresses from. That can be the network
itself (DHCP), or you type them in, or switch the card off. Nothing changes before a click on
*Apply*, and *Revert* goes back to what is used now. The network mask can also be a number of bits,
such as 24. A restart brings back what it was at first.

*Sound* changes the volume, also with the arrow keys and the mouse wheel, or M to mute it, and
switches the sound at the start of the desktop on or off. You can hear a change at once in what is
being played. It also lists the outputs of the sound card, and most cards can tell whether something
is plugged in there.

If inFlux is [installed](#installing), it keeps the settings for the display and the sound, and
otherwise they are only valid until the next restart.

**The task manager**, in the menu of the dock, lists all processes, with the time of the processor
and the memory that they use, and shows both for the whole computer. With several processors, 100%
means that all of them are busy, and a right click on that graph shows one for each processor in its
place. With a graphics card that inFlux can [draw with](#graphics), another graph shows how much of the
time it is busy. A click on the title of a column sorts by it, and another one the
other way round. *End Task*, the Delete key or the right mouse button end the selected process,
after a question. Every window belongs to a process of its own, so this also gets rid of a window
whose program hangs. Changes in it that are not saved are lost. The desktop itself and `init`, which
starts it, cannot be ended here.

**Gears**, in the menu of the dock, shows three gears that turn each other, drawn with
[OpenGL](#graphics). The mouse or the arrow keys turn the view, and the space bar stops them. The
title has the number of images per second, and whether the graphics card draws them or the processor.

In a terminal, `top` shows the same list. The keys `c`, `m`, `t`, `n` and `i` sort it by processor,
memory, time, name and number, and `q` quits.

The programs with windows are also commands: `files [directory]`, `editor [file]`, `browser [address
or file]`, `settings [display | network | sound]`, `disks`, `gears`, `installer`, `terminal` and
`taskmanager`. With `&` at the end, as in `editor notes &`, the shell does not wait for them.

To get just a shell on the whole screen, choose *inFlux (text mode)* in the boot menu. That also
happens if there is no screen that the desktop can draw on. Then QEMU's terminal shows all output.

### The resolution

At first, the boot loader chooses the resolution that the monitor is made for, if it can. How it can
be changed depends on the graphics card:

- With the standard card of QEMU, *Apply* changes it at once. Then there is a question whether to
  keep it, and without an answer within 15 seconds, the old one comes back.
- With all others, so also on real computers, only the boot loader can change it. Therefore inFlux has
  to be [installed](#installing), and the computer has to be restarted. The desktop then asks whether
  to keep the new resolution. Until you click on *Keep*, this is only a trial: if you cannot see
  anything, switch the computer off and on again, and the old one is back.

To choose a resolution without installing inFlux, press E in the boot menu, add a line such as
`resolution: 1280x720x32`, and start with F10. This is valid for one start. If the firmware of the
computer does not offer this resolution, the boot loader takes another one.

The settings are in `/etc/display.conf`, and the resolution for the boot loader is in
`/boot/limine/limine.conf`. The text mode always uses what the boot loader has chosen.

## Disks

`make run` creates `disk.img`, an empty FAT32 disk of 512 MiB, and connects it as `hda`. The CD that
inFlux starts from is `hdc`. To use the files on a disk, mount it on a directory, here or in the
window *Disks* of the desktop:

```
influx / % mount hda /mnt
influx / % echo this stays > /mnt/note.txt
influx / % mkdir /cd; mount hdc /cd
influx / % lsblk
NAME    TYPE         SIZE       FREE  MOUNTED ON
hda     disk    512.0 MiB  510.9 MiB  /mnt (fat32)
hdc     cdrom     5.1 MiB             /cd (iso9660, read-only)
influx / % umount /mnt
```

`umount` says `in use` while a program has a file on the disk open, or while the shell or another
program is in one of its directories. `cd /` gets the shell out of there.

Changes are written right away, so nothing is lost if you close QEMU without `umount`. While it is
not running, you can also access the disk from Linux, for example with
`mcopy -i disk.img ::/note.txt .` from the package `mtools`. After `make run-uefi` there is also a
file `NvVars` on it, in which the UEFI firmware keeps its settings.

To use another disk image, run `make run DISK=<path>`. For more drives, add something like
`QEMU_EXTRA="-drive file=other.iso,if=ide,index=3,media=cdrom"`, which becomes `hdd`. Partitions
are called `hda1`, `hda2` and so on. With `MACHINE=q35`, the names start with `sd` instead, such as
`sda` for the disk and `sdc` for the CD.

`make run NVME=nvme.img` adds an NVMe disk, and creates it first if there is no such file. Its name
is `nvmea`, and further ones are called `nvmeb`, `nvmec` and so on.

`mkfs hda` formats a disk or partition with FAT32. If there is something on it, `mkfs` refuses,
unless you add `-f`. It needs at least 33 MiB, or 257 MiB if the disk has sectors of 4 KiB, as some
NVMe disks do. `-n` gives the disk a name, as in `mkfs -f -n backup hda`.

> [!WARNING]
> Don't give inFlux a disk with files that you have no copy of.

## Installing

When inFlux starts from the CD, everything but mounted disks is in memory, and gone after a restart.
To keep it, install inFlux on a disk, with *Install inFlux* in the menu of the dock, or with a
command:

```
influx / % install -f hda
Preparing the disk...
Copying files...
100%
Installing the boot loader...
inFlux is installed on hda. To use it, restart the computer without the CD.
```

This takes the whole disk, which has to have at least 36 MiB, or about 260 MiB if its sectors have 4
KiB. Without `-f`, `install` refuses if there is something on it. What you have created or changed
since the start is copied as well, except for `/tmp`, `/mnt` and mounted disks. In QEMU, this starts
what is on `disk.img`:

```sh
make run-disk
```

`make run-disk-uefi` does the same with UEFI, and `DISK=<path>` works for both. `make run` still
starts from the CD, where the installed system is a disk that you can mount, such as `hda2`.

From Linux, `mcopy -i disk.img@@2M ::/etc/motd .` gets files from an installed disk, as the
partition with them starts at 2 MiB.

An installed inFlux works with BIOS and UEFI. `/` is on the disk then, and only `/tmp` is in memory.
As the disk has FAT32, upper and lower case make no difference in the names of files. The kernel is
in `/boot`, and the boot menu in `/boot/limine/limine.conf`. You can also install from there on
another disk, which makes a copy with all your files. There is no way to update an installed inFlux
yet, other than to install it again, which erases the disk.

> [!WARNING]
> There is no way to keep another system on the same disk. The installer erases all of it.

## USB

`make run USB=stick.img` plugs in a USB stick, and creates it first if there is no such file. Its
name is `usba`, and it can be used like any other disk. Further ones are called `usbb`, `usbc` and
so on.

Everything can also be plugged in and unplugged while inFlux is running. In QEMU, commands for that
go into its monitor, which is in the menu under *View*, *compatmonitor0*:

| Command | What it does |
| --- | --- |
| `device_del stick` | unplug the stick |
| `drive_add 0 if=none,id=other,file=other.img,format=raw` | get the file `other.img` ready |
| `device_add usb-storage,drive=other,id=other` | plug it in as another stick |
| `device_add usb-kbd,id=kbd` | plug in a USB keyboard, which QEMU then uses for what you type |
| `device_add usb-mouse,id=mouse` | plug in a USB mouse |

The mouse of `make run` is a USB tablet, because that tells inFlux where the pointer is, and so QEMU
does not have to capture it.

Use `umount` before you unplug a stick. If you forget it, what was written before is still there,
but programs that use the stick get errors, and its directory has to be unmounted afterwards.

## Network

`make run` gives the computer an NE2000 network card, and QEMU simulates a router behind it. inFlux
gets its address from there by itself, so this works right away:

```
influx / % ifconfig eth0
eth0   Realtek RTL8029, 52:54:00:12:34:56, packets up to 1500 bytes
       address 10.0.2.15/24, gateway 10.0.2.2, dns 10.0.2.3 (DHCP)
       received 2 packets, 1.1 KiB; sent 3 packets, 734 B; 0 errors
influx / % wget https://example.com/
index.html: 577 B, 563.4 KiB/s
```

| Command | What it does |
| --- | --- |
| `ifconfig` | show the network cards and their addresses, as the page *Network* of the settings does |
| `ifconfig eth0 10.0.2.20/24 gateway 10.0.2.2 dns 10.0.2.3` | choose the addresses yourself |
| `ifconfig eth0 dhcp` | get them from the network again |
| `ifconfig eth0 off` | do not use this card |
| `ping [-c count] [-s size] host` | see whether a computer answers |
| `wget [-O file] url` | get a file from a web server |
| `nc host port` | connect to a program on another computer |
| `nc -l port` | wait for a connection |
| `netstat` | list all connections |

With `-u`, `nc` sends single messages (UDP) instead. As it uses its input and output, it can also
copy files, such as with `nc -l 5000 > file` on one side and `nc host 5000 < file` on the other.

Your own computer has the address 10.0.2.2 in there. The router lets nothing in from outside, unless
you tell it to. This makes port 5000 of inFlux available as port 5000 of your computer:

```sh
make run NIC=user,model=ne2k_pci,hostfwd=tcp:127.0.0.1:5000-:5000
```

On a real computer, inFlux can also use the Realtek RTL8111, which is on many mainboards and also
called RTL8168. For this one, `ifconfig` shows how fast the connection is, or `no cable`. When a
cable is plugged in, inFlux asks for an address right away. QEMU does not have this card. `dmesg`
shows what the kernel says about it, in the lines with `rtl8111:`. If there is still no address after
about 15 seconds, it also says there how many packets have got through, and what the card itself has
counted.

There often is no answer to `ping` from the internet, as Linux has to allow QEMU to pass that on.
Instead of `ne2k_pci` you can also use `ne2k_isa`, an older kind of the same card.

### Encryption

With an address that starts with `https://`, `wget` and the web browser encrypt the connection (TLS
1.3), so that nobody on the way can read or change what is sent. The server has to prove who it is
with a certificate. If that has expired, is for another name, or is not from one of the authorities
in `/etc/ssl/certificates.pem`, they refuse to go on. They also do if the server wants to send them
on to an address without encryption.

To use a server of your own, add its certificate to that list. This only lasts until the restart,
unless inFlux is [installed](#installing). To have it on the CD, put it into `initramfs/etc/ssl/certificates.pem`:

```sh
cat server.pem >> /etc/ssl/certificates.pem
```

Certificates are only valid for some time, so the clock of the computer has to be about right. There
is no check whether one has been withdrawn before its time.

> [!WARNING]
> The encryption was written for this project and nobody has examined it, so don't trust it with
> real secrets. Everything but `https://` is not encrypted at all, and there is no firewall.

## Sound

Open **Audio Player** from the dock menu, double-click a WAV file in File Manager, or run
`audioplayer [file.wav]`. Use **Open** or Ctrl-O to enter a path. Space pauses or resumes playback,
and Escape stops it. With a file still open, **Play** starts it again from the beginning.

When the desktop starts, there is a short sound. The terminal command `play` plays files:

```
influx / % play /usr/share/sounds/startup.wav
```

Both players support uncompressed PCM WAV files. With several files, `play` plays one after the
other. Without any, it reads its input, as in `cat music.wav | play`. Only one program at a time can
play something.

In QEMU, you hear it on your own computer. A real computer needs Intel High Definition Audio, which
most have, also those with processors from AMD. The sound comes out of the jacks for speakers and
headphones, and out of built-in speakers unless headphones are plugged in, but not over HDMI,
DisplayPort or USB. `dmesg | grep hda` shows what inFlux has found.

The page *Sound* of the [settings](#desktop) has the volume, which is 75 % at first. Each percent is
0.4 dB, and 100 % leaves the sound as it is in the file. The settings are in `/etc/sound.conf`.

To have another startup sound, replace `initramfs/usr/share/sounds/startup.wav`. If inFlux is
[installed](#installing), you can do that in there, with the file `/usr/share/sounds/startup.wav`.

## Graphics

Programs can draw in three dimensions with OpenGL, as it was in version 1.1: triangles, lines and
points, with light, textures, fog, transparency and a depth for every pixel. This works on every
computer, as the processor can do all of it.

With a Radeon HD 4850, or another card with the same chip (RV770), such as the HD 4830, 4870 and
4890, the card draws the triangles. The firmware of the computer has to show its picture with this
card, and inFlux keeps that as it is. If the card hangs, inFlux resets it, and programs go on with
the processor. After three times it is not used any more until the next restart.

The desktop uses such a card as well: each window, the dock, the wallpaper and the pointer are
pictures in its memory, which it puts together and copies to the screen. The processor only draws
what looks different inside of them. The result is the same as without a card. If the card hangs, the
processor draws the whole desktop until the next restart.

> [!NOTE]
> On a real HD 4850, all 22 pictures of `gltest` are right. The other cards with this chip have not
> been tried. Drawing the desktop with the card has only been tested with a simulated one so far.

These commands show whether it works:

| Command | What it does |
| --- | --- |
| `dmesg \| grep radeon` | show what inFlux has found, and the state of the card if it has hung |
| `gltest` | draw 22 pictures and check them. With a card, its pictures have to look like those of the processor |
| `gltest -w` | show these pictures in a window, drawn by the processor on the left, and by the card on the right. The arrow keys go to the next one |
| `gears -s` | let the processor draw the gears, even if there is a card |

## What it can do

**Kernel**
- Lives in the higher half of the address space, with separate permissions for code, constants
  and data
- Manages memory with a bitmap of page frames, 4-level page tables and a heap (`kmalloc`,
  `kfree`)
- Switches between threads every 10 ms, round-robin, and has spinlocks, mutexes and wait queues
- Uses up to 64 processors or cores at the same time. All take the next thread from the same queue.
  The first one handles the interrupts of all devices
- Shows registers and a backtrace when it crashes

**Programs and files**
- Programs are ELF files that run in ring 3, each in its own address space, and talk to the
  kernel through 72 system calls
- Each has its own floating-point registers (x87 and SSE), which the kernel itself does not use
- New processes are started with `spawn` instead of `fork` and `exec`
- A virtual file system with files and directories in memory, filled from an archive at boot, or on
  the disk that inFlux has been installed on
- Pipes and process groups

**Desktop**
- A program in user mode that manages the screen and the windows, and only draws what has changed,
  with the graphics card if possible
- Each window belongs to a process of its own, which draws the content and sends it to the desktop.
  If one crashes or hangs, the others go on
- Windows that can be moved, resized, minimized, maximized and overlap, a dock, a clock, terminals, a file manager, a
  window for disks, another one for the settings of the display, the network and the sound, a text
  editor, a web browser and a task manager
- Changing the resolution, at once or with the boot loader, and drawing everything two or three times
  as large
- The kernel gives the desktop the screen, passes on keys and the mouse, carries the messages
  between it and the programs, and does the work of a terminal. Mice can be PS/2 or USB ones

**Disks**
- NVMe disks, SATA (AHCI), IDE and USB hard disks and CD drives, and partitions (MBR and GPT), which
  can be created and deleted
- FAT32, for reading, writing and formatting, with long names. What belongs together is written
  in an order that keeps the disk intact if the power fails
- An installer, which makes a disk start inFlux with BIOS and UEFI
- ISO 9660, with the long names of Rock Ridge and Joliet, and symbolic links

**USB**
- Controllers for USB 3 (xHCI), which also handle older devices
- Keyboards, mice, tablets, sticks, hard disks, CD drives, card readers and hubs, which can be
  plugged in and unplugged at any time

**Network**
- Realtek RTL8111, RTL8168 and RTL8411 network cards with up to 1000 Mbit/s, and NE2000 cards and
  compatible ones, for PCI and ISA
- IPv4, with ARP, ICMP, and putting split packets together again
- TCP, which sends again what gets lost, and adapts to how much the network and the other side can
  take, and UDP
- Addresses from a DHCP server or chosen by hand, and looking up names (DNS)
- Encrypted connections to servers (TLS 1.3, with X25519, and ChaCha20-Poly1305 or AES-128-GCM), whose
  certificates are checked (RSA, and ECDSA with P-256 and P-384)
- A random number generator for keys, which is fed by the CPU and by the times of interrupts

**Sound**
- Intel High Definition Audio, with a search for the way through the sound chip to each jack and
  speaker, as every kind of chip is different
- Sound with 16 bits at the rates that the card has, and conversion of files with others
- A volume that works the same way on every card, as it is applied to the samples

**Graphics**
- A library with the functions of OpenGL 1.1, except for the stencil and accumulation buffers,
  `glRenderMode`, evaluators, `glBitmap`, `glDrawPixels`, `glTexGen` and `glPushAttrib`
- Drawing with the processor, with the same results
- A driver for the Radeon HD 4850 and its relatives, which loads programs into the card for the
  colours, textures and fog, and has it copy the finished image into the memory of the computer or,
  for the desktop, to the screen

**Web browser**
- Reads HTML the way the standard describes, also if tags are missing or in the wrong order
- CSS with selectors, the cascade, variables, `calc()`, nesting and `@media`, and the attributes for
  colours and sizes of old pages
- Layout of blocks, lines, floating boxes, tables, flexible boxes, grids and positioned boxes
- PNG, JPEG, GIF and WebP pictures of all usual kinds, also interlaced, progressive and moving ones,
  in the page and behind it
- SVG drawings, as files and in the page itself, which are sharp in every size: shapes, text,
  gradients, patterns, masks, markers, style sheets and most filters
- Round corners, shadows, and linear, radial and conic gradients
- Cookies, pages that are compressed with gzip, bookmarks, zoom, finding and copying text
- Forms, history, and pages in UTF-8 and the encoding of Windows for western languages
- JavaScript with classes, modern syntax, promises, `async`, generators, regular expressions, typed
  arrays and `Proxy`: every script is compiled for a small virtual machine, which frees memory that
  is not needed any more
- The document for scripts: elements, events, styles, forms, timers, history and dialogs, which is
  enough for libraries such as jQuery, React and Vue
- Other processes load the files and decode the pictures, so the window does not stand still

**Shell**
- Pipes (`a | b`), background jobs (`a &`, `jobs`, `fg`, `kill`) and redirection (`<`, `>`,
  `>>`, `2>`)
- `a && b` runs `b` only if `a` succeeds, `a || b` only if it fails
- Variables: `name=value`, `$name`, `${name}`, `set` to list them and `unset name`. As in zsh, a
  value is not split at blanks, and a `*` in it is no wildcard
- `~` for `/home`, as in `cp /etc/motd ~` or `cat ~/notes`. `cd` alone goes there as
  well, or to `/` if there is no `/home`
- Wildcards (`*`, `?`, `[a-z]`, `[!a-z]`), also for directories, as in `cp */*.txt /mnt`. If no file
  matches, the command does not run, as in zsh
- Line editing, history, quoting, scripts, and Ctrl-C to stop a program
- Commands: `cat`, `clear`, `cp`, `dmesg`, `echo`, `grep`, `head`, `hello`, `ifconfig`, `install`,
  `ls`, `lsblk`, `mkdir`, `mkfs`, `mount`, `mv`, `nc`, `netstat`, `ping`, `play`, `pwd`, `rm`,
  `rmdir`, `sleep`, `top`, `touch`, `umount`, `wc`, `wget`. `cp -r`, `mv` and `rm -r` work on whole
  directories

**Not there (yet)**
- IPv6, Wi-Fi, and other network cards
- Older encryption than TLS 1.3, which some servers still need, and encryption for servers in inFlux
- JavaScript modules, `<canvas>`, SVG drawings that move, AVIF pictures, and letters other than Latin
  ones in the browser
- Installing beside another system on the same disk, and updating an installed inFlux
- FAT12 and FAT16, and creating extended and logical partitions
- Selecting text in a terminal, and choosing several files at once in the file manager
- Recording, several programs that play sound at once, and other sound cards
- Other graphics cards, programs for the card (shaders), and changing the resolution on real computers
  without a restart
- USB sound and so on, controllers older than USB 3 (EHCI, OHCI, UHCI), and noticing that a card is
  put into a card reader that is already plugged in
- Showing when a file was changed
- `2>&1`, `if` and loops, arguments of scripts (`$1`), passing variables on to programs, and pausing
  a program with Ctrl-Z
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

Programs that use the network need [network.h](user/include/network.h) as well. A small example is
[nc.c](user/bin/nc.c). For encrypted connections there is [tls.h](user/include/tls.h), and to
get files from web servers [http.h](user/include/http.h), which [wget.c](user/bin/wget.c) uses.
Programs that play sound need [sound.h](user/include/sound.h), as [play.c](user/bin/play.c) does.

Programs with a window use [gui.h](user/include/gui.h) as well, which has windows, buttons, text,
icons and dialogs. A small example is the terminal, [terminal.c](user/bin/terminal.c).

To draw with OpenGL, include [GL/gl.h](user/include/GL/gl.h), and
[gl_context.h](user/include/gl_context.h), which tells how to get the image. An example is
[gears.c](user/bin/gears.c). The mathematical functions are in [math.h](user/include/math.h).

## Testing

The boot menu has self-tests for memory, the scheduler, the file system, disks, the network
and user space.
Each one prints `all passed`, which is easiest to see in QEMU's terminal, and then goes on to the
desktop. The one for disks only uses a
directory of its own, `influx-selftest`, on the first disk with FAT32, and removes it at the end.
It only formats disks that it simulates in memory.
The crash tests in the same menu make the kernel fail on purpose, to show that it notices and
reports it.

## Where things are

| Path | Contents |
| --- | --- |
| `src/arch/x86_64` | startup, interrupts, timer, PCI, power, context switch, entry into user mode |
| `src/mm` | page frames, page tables, heap, access to user memory |
| `src/proc` | threads, locks, processes, ELF loader, system calls |
| `src/fs` | virtual and in-memory file system, mounting, ISO 9660, disk cache, pipes, messages |
| `src/fs/fat32` | FAT32 |
| `src/net` | network interfaces, ARP, IP, ICMP, UDP, TCP, DHCP and sockets |
| `src/drivers` | serial port, screen, keyboard, mouse, consoles, clock, IDE, SATA, NVMe, partitions, NE2000, RTL8111, sound, graphics |
| `src/drivers/hda` | Intel High Definition Audio: the controller and the sound chips |
| `src/drivers/radeon` | the Radeon HD 4850; `radeon.h` describes its parts |
| `src/drivers/usb` | USB controllers, hubs, keyboards, mice and drives |
| `src/kernel` | `kmain`, boot information, random numbers, panics |
| `src/lib` | strings, Unicode, formatted output and the cipher ChaCha20 |
| `src/abi` | what the kernel and programs share: system calls, error numbers, structures |
| `user/lib`, `user/include` | the library for programs |
| `user/gui` | the library for programs with windows |
| `user/gl` | the library for OpenGL |
| `user/tls` | the library for encrypted connections: ciphers, signatures, certificates and TLS |
| `user/http` | the library for addresses and files on web servers |
| `user/picture` | the library for reading PNG, JPEG, GIF, WebP and SVG files |
| `user/javascript` | the library for JavaScript, without anything about web pages |
| `user/inflate` | the library for reading what is compressed as in PNG and gzip files |
| `user/bin` | the programs, with the shell in `user/bin/sh` and the desktop in `user/bin/desktop` |
| `user/bin/browser` | the web browser; `browser.h` describes its parts |
| `initramfs` | other files for the root directory |
| `limine.conf` | the boot menu of the CD; the one for installed systems is in `initramfs/boot/limine` |

## License

inFlux is available under the [MIT license](LICENSE). Some parts come from others and keep their
own licenses:

- The console font in `src/drivers/font.c` is by Dmitry Bolkhovityanov, under the terms at the
  top of that file.
- The fonts of the desktop in `user/gui/fonts.c` and, for the sizes *Double* and *Triple*, in
  `initramfs/usr/share/fonts/desktop.letters` are made from Liberation Sans, by Google and Red
  Hat, under the SIL Open Font License, which is in `initramfs/usr/share/fonts/LICENSE-Liberation`.
- The fonts for web pages in `initramfs/usr/share/fonts` are Times, Helvetica and Courier from the
  X Window System, by the same, under the terms in the `README` there.
- The icons in `initramfs/usr/share/icons`, except for the inFlux logo and the bookmarks,
  are from the Tango Desktop Project, which has released them into the
  [public domain](https://commons.wikimedia.org/wiki/Tango_icons).
- The wallpaper, `initramfs/usr/share/wallpapers/bamboo.jpg`, is a photo by
  [@kazuend](https://unsplash.com/@kazuend) on [Unsplash](https://unsplash.com), under the
  [Unsplash License](https://unsplash.com/license).
- The startup sound, `initramfs/usr/share/sounds/startup.wav`, is a modified and shortened version
  of a sample from the Zero-G sample library, edited in Audacity.
- The programs for the command processors of the Radeon HD 4850 in
  `initramfs/usr/share/firmware/radeon` are by AMD, under the terms in the `README` there.
- The list of trusted certificates in `initramfs/etc/ssl/certificates.pem` is the one of Mozilla, under
  the [Mozilla Public License 2.0](https://mozilla.org/MPL/2.0/).
- Limine is downloaded during the build and is part of the finished image. If you pass on
  `build/influx.iso`, include its license, `third_party/limine/LICENSE`.
