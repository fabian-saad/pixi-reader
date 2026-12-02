// Free single-header audio decoders:
//   minimp3 (lieff, CC0)                    MP3
//   dr_wav (mackron, Public Domain/MIT-0)   WAV
//   stb_vorbis (nothings, Public Domain)    OGG Vorbis
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "minimp3.h"
#include "minimp3_ex.h"
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_WCHAR
#include "dr_wav.h"
#define STB_VORBIS_NO_PUSHDATA_API
#define get_bits stbv_get_bits          // avoid a name clash with minimp3
#include "stb_vorbis.c"
#undef get_bits
#undef L
#undef C
#undef R
#undef PLAYBACK_MONO
#undef PLAYBACK_LEFT
#undef PLAYBACK_RIGHT
