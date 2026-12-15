Hi Jason,

Thank you for including the screen reader work in SonoBus RP 1.4.3 and Hub 1.3.9. I use JAWS on Windows, and it makes a real difference to have it in the official versions.

I went through player 1.4.4 and the Hub 1.3.9 changes for screen reader problems. The Hub changes are fine, and the new video settings all have names. I found one screen reader problem in the player, and one build problem that isn't about accessibility.

1. Video link window: some of the new texts can't be reached with the keyboard. The lines that say how much upload the video needs, whether you are joining the video room or a fixed list of players, and which Extra parameters were left out are plain text. Tab skips them, and nothing is spoken when they change. For example, I can choose High 8 Mbps and never hear what it does to my upload. In the fix they are spoken when they change, and they are also the description of the control they belong to.
Where: Source/VDONinjaView.h, updateUploadText() and updateState()
Fix: https://github.com/BlindRyan/sonobus-rp-accessible/commit/bf0323a64be0ecca304b4a6e7d617f7ec2888f8e
and one include line it needs: https://github.com/BlindRyan/sonobus-rp-accessible/commit/fc4d8589959a2fa95c7c6b357d040662fc023e5c

2. The Windows player doesn't compile with the ASIO SDK that Steinberg's download link gives now. The newer SDK uses its own number type, ASIOInt32, where JUCE's ASIO code passes pointers to long, so the compiler stops with error C2664. The fix takes the type from the SDK itself, so it should work with both older and newer SDKs.
Where: deps/juce/modules/juce_audio_devices/native/juce_ASIO_windows.cpp, for example open(), refreshBufferSizes() and readLatencies()
Fix: https://github.com/BlindRyan/sonobus-rp-accessible/commit/cd198eee50573b0c609ef69cd43b73585a79e41e

The fixes are small commits on top of your 1.4.4 code, so you can take them as they are. I'm happy to test anything with JAWS.

Thanks,
Ryan
