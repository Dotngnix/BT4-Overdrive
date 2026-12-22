/* WiiU-PORT-LAB: force-included in port/src/gs/snd_ma.c for the Wii U build (ppc_headless.py --wiiu).
   snd_ma.c uses miniaudio only to decode files (ma_decoder); it opens no audio device. Without device I/O and
   threading miniaudio needs none of what devkitPPC's newlib lacks (dlfcn.h for loading backends, the pthread
   scheduling calls); the Wii U's sound output will be a backend of its own. */
#define MA_NO_DEVICE_IO
#define MA_NO_THREADING
#define MA_NO_RUNTIME_LINKING
