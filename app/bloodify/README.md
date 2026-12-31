# Bloodify

A Spotify player for the Mac, written in Blood. It needs Spotify Premium for Spotify's songs; songs on the Mac play without.

    app/bloodify/build.sh        builds out/Bloodify.app

Then open `out/Bloodify.app`. **V** turns the window into the visualizer and back, **⌘K** finds and does everything; the other keys are under Settings.

## How it is put together

Five kinds of threads, which talk through channels only:

- the window: `state.blood` is everything it shows, `on.blood` is what happens, `draw/` draws it. It waits for nobody.
- the player (`player.blood`): a song's bytes through the decoder and the equalizer to the speaker, the next song right behind the last frame.
- the library (`spotify.blood`): the only one that talks with Spotify, over `librespot`.
- the visuals (`screen.blood`): draws on textures of its own and hands them to the window; it rests when nobody sees them.
- two workers for covers and files (`workers.blood`).

A change shows at once and is sent after. If Spotify refuses it, it is taken back here too (`model/library.blood`).

`mac/bloodify.m` is what only macOS offers: media keys and Now Playing, the menu bar, choosing a folder, moving the window, textures.
On Windows `win/bloodify.c` does the same, and `win/now.c` tells Windows what plays and takes its media keys, and `win/tray.c` is the sign beside the clock with its menu (`tray.blood`). `build.ps1` builds `out\MusiQ`.

## Where it keeps things

- `~/Library/Application Support/Bloodify`: `state.json` (where it was), `library.json` (what it showed), `Visuals` (your own `.wgsl` files)
- `~/Library/Caches/Bloodify`: covers, and songs that were heard, as Spotify sends them (at most 500 MB; Settings clears them)
- the Keychain, entry "Bloodify": the sign-in

## Tests

    blood test app/bloodify                              the model, the player to the frame, clicks and keys
    blood run bloodify.shots.main -- OUT                 pictures of every screen, without a window
    blood build bloodify.real.main -o out/real            the app in a real window behind the desktop, with real clicks and keys
    blood run bloodify.fake.main -- HOME SCENE MS [PNG]  the whole app without a window or a sound

The last one has a made-up library, or talks to the pretended Spotify of `librespot/fake` (see `pretend/fake.blood`).
