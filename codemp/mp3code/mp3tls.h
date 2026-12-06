#pragma once

// decoder state is per thread
#ifdef _MSC_VER
#define MP3_TLS __declspec(thread)
#else
#define MP3_TLS __thread
#endif
