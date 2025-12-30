# BattTray

A tiny Windows system tray utility that shows battery percentage as a numeric icon.

## Features

- Compatible with **Windows 95 and later**
- Displays battery percentage directly in the system tray icon
- Lightweight resident application
- Right-click tray menu to exit

## Build

Tested with MinGW.org GCC 6.3.0:

```bat
mingw32-gcc -Os -s batttray.c -o batttray.exe -mwindows -luser32 -lgdi32 -lshell32
```