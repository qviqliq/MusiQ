<p align="center"><img src="docs/icon.png" width="112" alt=""></p>
<h1 align="center">MusiQ</h1>
<p align="center">A small, fast Spotify player for Windows, with visualizers that follow the music.</p>

![Home](docs/home.jpg)

MusiQ plays your Spotify library and the songs on your PC, and turns into a full-window visualizer. It is a native program of about 9 MB, with no browser inside. It is the Windows version of [Bloodify](https://github.com/awesamarth/bloodify), a player for the Mac by [Awesamarth](https://github.com/awesamarth), written in [Blood](https://blood-lang.org).

> **Unofficial.** MusiQ is not made by, for or with Spotify. It talks to Spotify the way its own apps do, not through a public interface for players. That may break Spotify's terms, it can stop working any day, and what Spotify does with an account that uses it is up to them. Use it at your own risk.

## Install

1. Download `MusiQ-Setup-1.3.2.exe` from [Releases](../../releases/latest) and run it.
2. Choose the folder, and whether you want a shortcut in the Start menu, on the desktop, or both.
3. Open MusiQ and sign in. That happens in your browser, on Spotify's own page.

The installer is not signed, so Windows may show "Windows protected your PC". If you trust the download, click **More info**, then **Run anyway**. No administrator rights are needed. To check the file, compare the output of `Get-FileHash MusiQ-Setup-1.3.2.exe` with the `.sha256` file beside it.

MusiQ looks for a newer version on GitHub when it starts and every 6 hours. When there is one it says so, and **Settings › Update** fetches and installs it. Nothing is installed without your click, and the looking can be turned off there. Version 1.1.0 and older have no such button: install this one over them by hand.

To remove MusiQ, go to **Settings › Apps › Installed apps**. The uninstaller asks whether your settings, sign-in and cache should go too.

### What you need

- 64-bit Windows 11 on an Intel or AMD processor. It has only been tried on Windows 11.
- Spotify Premium for Spotify's songs. Songs on your PC play without an account.

## What it does

![The visualizer](docs/visualizer.jpg)

- **Your library:** playlists and folders, Liked Songs, albums, artists and podcasts, Made for you, search from every page
- **Playlists:** make, rename, reorder and delete them, drag and drop, undo with Ctrl+Z
- **Playing:** a queue you can reorder, shuffle, repeat, song radio, a ten-band equalizer with presets, and songs that fade into each other by up to 12 seconds if you like (not through Spotify's own player)
- **Eight visualizers**, and your own: each is one small text file. They contain fast, flashing light
- **Mini player:** a small window that stays over all others, with the cover, the buttons and the song's place
- **Sleep timer:** the music gets quiet and stops after 15 minutes to 2 hours, or at the end of the song
- **Keys in all of Windows**, off at first: change songs and the volume from a game or any other program, with keys you choose
- **Columns that move with the song** along the player at the bottom, in colours that change by themselves
- **Lyrics** that follow the song, when Spotify has them; click a line to go there
- **Songs from folders on your PC:** MP3, AAC, ALAC, FLAC, WAV, AIFF
- **At home in Windows:** the song, its cover and the buttons show in Windows' own media controls, and the icon by the clock has a menu with everything you need most
- **A look of its own**, down to the window's frame and the menu by the clock
- **Start with Windows**, if you like, and then only as the icon by the clock
- **Close to the tray:** choose in the settings whether the window's cross quits MusiQ or lets the music go on
- **Four themes of the whole window**: the standard one, Vinyl (warm and serif, with round covers), Polar night (northern lights behind the panels) and Light day
- **Eight colour themes** for the buttons, the marks, the window's edge and the tray menu
- **English and Russian**, and an optional *Liquid glass* look, in every theme: panes of glass over the melted cover of the song

![Liquid glass](docs/glass.jpg)

![Lyrics](docs/lyrics.jpg)

![Settings](docs/settings.jpg)

The library in these pictures is made up.

It does not control or play on other devices, and it has no offline downloads.

### Some accounts cannot play

Spotify is closing the way MusiQ gets songs, account by account. Every player built on librespot has [the same problem](https://github.com/librespot-org/librespot/issues/1649). On such an account you can sign in and see your library, but Spotify's songs don't play, even with Premium. It isn't a ban, and Spotify's own apps keep working.

MusiQ finds out as you sign in, says so, and offers another way: **Settings › Spotify's player**. Songs then play through [Spotify Soloist](https://developer.spotify.com/documentation/soloist), Spotify's own small player, beside MusiQ. You set it up once:

1. Make a free key on [Spotify's page](https://developer.spotify.com/dashboard/soloist) and copy it. It is kept encrypted on your PC.
2. MusiQ downloads Soloist from Spotify. It is not part of this repository or of the installer.
3. Choose "MusiQ" once among the devices in Spotify's app, on the same network.

## Keys

| | |
| --- | --- |
| Space | play and pause |
| Ctrl ← Ctrl → | the song before, the next song |
| ← → | 5 seconds back, 5 on |
| Ctrl ↑ Ctrl ↓ | louder, quieter |
| Ctrl+K | every command, every playlist; the commands are in the settings too |
| Ctrl+L or / | search |
| Ctrl+F | find in this list |
| V | the visualizer, and back; the screen stays on while it plays |
| Ctrl+M | the mini player, and back |
| L Q E P | lyrics, queue, equalizer, now playing |
| S R M | shuffle, repeat, mute |
| F11 | full screen |
| ? | all keys |

## What is kept, and where

Everything is in `%LOCALAPPDATA%\MusiQ`: settings, your library's last state, covers, and songs you heard, as Spotify sent them (at most 500 MB). The sign-in is there too, encrypted for your Windows account. Your password never reaches the app.

There are no statistics and no trackers. The app talks to Spotify's servers, and to GitHub to look for a newer version; that question carries the version of MusiQ and nothing else. Turn off **Look for updates by itself** in the settings and it only asks GitHub when you press the button.

## Build it

You need [Blood](https://blood-lang.org) 0.0.26, LLVM's `clang` and `llvm-rc`, and the Windows SDK. `BLOOD_CC` has to point at `clang.exe`.

```powershell
app\bloodify\build.ps1          # makes out\MusiQ
app\bloodify\setup\build.ps1    # packs it into out\release\MusiQ-Setup-1.3.2.exe
blood test app/bloodify         # the tests
```

[app/bloodify](app/bloodify/README.md) tells how the app is put together. The parts are packages of their own: [librespot](librespot/README.md) (Spotify), [vorbis](vorbis/README.md) (the decoder), [sound](sound/README.md) (speaker, equalizer, files), [soloist](soloist/README.md) and [visuals](visuals/README.md). The Mac's files are still here, but this version has not been built on a Mac.

## Licence and thanks

MIT, see [LICENSE](LICENSE). MusiQ is built on [Bloodify](https://github.com/awesamarth/bloodify) by Awesamarth. The Spotify part is a rewrite of [librespot](https://github.com/librespot-org/librespot) and learned from [Spotifast](https://github.com/crmne/spotifast), [Psst](https://github.com/jpochyla/psst) and [SpotifyScraper](https://github.com/AliAkhtari78/SpotifyScraper). [NOTICE](NOTICE) names everything it is built from.

Spotify is a trademark of Spotify AB.
