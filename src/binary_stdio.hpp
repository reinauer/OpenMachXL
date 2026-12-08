#pragma once
#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif
namespace machxl {
// Reports and JEDEC data carry their own line endings. On Windows the text
// mode of the standard streams would turn each \r\n into \r\r\n.
inline void use_binary_stdio()
{
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
}
}  // namespace machxl
