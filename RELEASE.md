Goodnight Mix now opens Rockbox's normal **Now Playing** screen when you accept a mix. Your usual Rockbox theme and controls work there while the timer runs in the background.

- Use **Player view** in the setup menu to choose **Rockbox Now Playing**, **Standard Rockbox list**, or **Radio style**.
- Standard Rockbox list shows the countdown and gives you pause, resume, and stop controls. Radio style shows a tuner dial with Night, Amber, and Moonlight color schemes.
- The timer checks that audio is advancing, excludes pauses, and lets the last song end naturally. Existing time, source, shuffle, and theme settings carry over from v1.0.0.

The downloadable plugin targets iPod Video 5G and 5.5G on Rockbox 4.0. Replace `/.rockbox/rocks/apps/goodnight_mix.rock` and launch **Plugins → Applications → goodnight_mix**. The ARM build and iPod Video simulator were verified. Physical-device testing is pending.
