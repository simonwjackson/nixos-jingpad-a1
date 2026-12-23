# jingpad_audio

The sound card of the JingPad A1, for tests. It works only with
`hardware.jingpad-a1.kernel.variant = "audio"`, and only after a kexec from the vendor's
kernel: the audio DSP must be in the state that kernel leaves.

Two devices: playback, which takes only silence from programs, and capture from two
microphones for two seconds. One fixed tone, 1 kHz at -40 dBFS for 200 ms, can go to one
speaker. That is on purpose. Nobody has listened yet, so nothing may be loud.

| File | What |
| --- | --- |
| `roc1-daily.c` | the start of the DSP, the card, and the checks around each stream |
| `roc1-daily-pcm.c`, `roc1-daily-mic-pcm.c` | playback with the tone, and capture |
| `roc1-agdsp.c`, `roc1-audio-ipc.c` | the start of the audio DSP, and its messages |
| `roc1-ap01.c`, `roc1-ap01-dma.c`, `roc1-mic-vbc.c` | the path between memory and codec |
| `roc1-sc2730-codec.c`, `roc1-sc2730-adc.c` | the codec in the PMIC |

The comments speak of stages: A is the start of the DSP, B is a stream of silence, and C
is the first sound that somebody hears. C has not happened.

The amplifiers have a driver in the kernel (`pkgs/kernel/variants/audio`), which keeps
them in reset.
