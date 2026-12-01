# Goodnight Mix

A Rockbox music timer that plays for at least the time you choose and then lets the current song finish. Preview the mix, rebuild it, or save it as a playlist before starting playback.

## Install

The included `goodnight_mix.rock` targets the iPod Video 5G and 5.5G running Rockbox 4.0. Copy it to `/.rockbox/rocks/apps/` and open **Plugins → Applications → goodnight_mix**.

## Make a mix

1. Set **Minimum time** between 1 and 240 minutes.
2. Choose **Any music**, **Genre**, **Playlist**, **Artist**, **Album**, or **Year range**. Year bounds are inclusive and either bound may be blank. For Genre, Artist, and Album, pick a Database tag or type its exact name.
3. Choose **Build and preview queue**. Scroll through the tracks and their lengths. With Shuffle off, a playlist follows its saved order.
4. Choose **Accept and play**, **Save as playlist**, or **Build another queue**. Saving writes a numbered M3U8 file to the Rockbox Playlist Catalogue folder, normally `/Playlists/`.

The playlist source reads local M3U and M3U8 files. Other sources use the Rockbox Database. Update the Database after adding or retagging tracks.

## While it plays

Play or Select pauses and resumes. Back offers to stop the mix. Pause and loading time do not count toward the minimum. The queue preview uses track lengths to estimate the ending. If the playable music is shorter than your minimum, the preview shows the needed repeats. If playback runs shorter than estimated, Goodnight Mix continues with the reviewed tracks until the timer is met.

Goodnight Mix plays one song at a time through Rockbox, so a new track cannot start after the final song. Keep the plugin open for the timer. Turn off Rockbox’s separate sleep timer before starting a mix. **Player theme** offers Night, Amber, and Moonlight on color screens.

## Build

The build patch targets Rockbox `v4.0-final` at commit `e094c599fa60236527f9e272e0b8309d7696e399`. Build against the firmware and device target that will load the plugin.

```sh
git clone --branch v4.0-final https://github.com/Rockbox/rockbox.git
cd rockbox
git apply /path/to/goodnight-mix.patch
mkdir build-goodnight
cd build-goodnight
../tools/configure --target=ipodvideo --type=n --no-ccache
make -j4
```

The plugin is built at `apps/plugins/goodnight_mix.rock` inside the build directory. The patch also registers the plugin under Applications. Goodnight Mix is licensed under GPL-2.0-or-later.
