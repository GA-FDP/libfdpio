# libfdpio

Fusion Data Platform I/O library: POSIX-style I/O over local paths and Pelican/HTTPS URLs (v3, libcurl).

## Overview

libfdpio provides a C/C++ interface for reading files either from local paths (plain POSIX calls) or from URLs. URLs are read over HTTP with libcurl: `pelican://` URLs are resolved through the Pelican director (federation discovery, then an origin lookup), `http(s)://` URLs are fetched directly, and `root(s)://` / `xroot(s)://` URLs are rewritten to `https://host:port/path`. Reads are HTTP range GETs, `fdpio_stat` is a WebDAV PROPFIND (depth 0) and `fdpio_listdir` is PROPFIND depth 1. No XRootD code is involved. The protocol details are recorded in `docs/protocol-notes.md`.

The library is distributed as the `libfdpio` conda package, version 3 (`libfdpio.so.3`). Versions 1.x of the same package were the original XRootD library (`libfdpio.so.1`); 2.x shipped under the name `libfdpio2` (`libfdpio2.so.0`) and can be installed alongside. The C API is unchanged from 2.x: public functions keep the `fdpio_` prefix. The header installs to `$PREFIX/include/fdpio/fdpio.h`; `pkg-config --cflags --libs fdpio` gives `-I$PREFIX/include/fdpio -lfdpio`, and consumers keep `#include <fdpio.h>`.

## API

### Core Functions

- `fdpio_init()` - Initialize the library
- `fdpio_open()` - Open a path or URL
- `fdpio_read()` - Read data from an open file
- `fdpio_lseek()` - Seek to a position in the file
- `fdpio_close()` - Close an open file
- `fdpio_cleanup()` - Release resources

### Utility Functions

- `fdpio_is_url()` - Check whether a path is a URL this library handles
- `fdpio_stat()` - Stat a path or URL
- `fdpio_listdir()` - List a directory (local or URL)
- `fdpio_set_token()` - Set authentication token
- `fdpio_error_string()` - Get last error message

## URLs are read-only

Opening a URL for writing, and `fdpio_write` on a URL, fail with `ENOTSUP`. Local paths support writing as usual.

## Environment Variables

- `BEARER_TOKEN` - bearer token, read from the environment on every request and sent only over `https://`.
- `BEARER_TOKEN_FILE` - token file used by `fdpio_init` when `BEARER_TOKEN` is unset (default `~/.fdp/token`).
- `FDPIO_PROTOCOLS` - comma-separated URL schemes treated as URLs (default `pelican,http,https,xroot,xroots,root,roots`).
- `FDPIO_CA_FILE` - CA bundle for TLS. Falls back to `X509_CERT_FILE`, then `SSL_CERT_FILE`, then libcurl's default.
- `FDPIO_CONNECT_TIMEOUT` - connect timeout in seconds.
- `FDPIO_STALL_TIMEOUT` - seconds without transfer progress before a request is abandoned.
- `FDPIO_RETRIES` - number of retries for transient failures.
- `FDPIO_MIN_READ` - minimum read size in bytes (default 0: exact range reads). A positive value enables a per-fd read-ahead buffer.
- `FDPIO_DISCOVERY_SCHEME` - scheme used for federation discovery. For tests only (the fake federation uses `http`).

### Authentication

Tokens are resolved in the following order:

1. **`BEARER_TOKEN`** - used directly if set
2. **`BEARER_TOKEN_FILE`** - read from this path if `BEARER_TOKEN` is not set
3. **`~/.fdp/token`** - default fallback

The token file should contain the bearer token on a single line, with optional trailing newline. The token is never sent to the Pelican director.

## Building

### With CMake

```bash
mkdir build && cd build
cmake ..
make
make install
```

### With Conda

```bash
conda build recipe/
```

## Usage Example

```c
#include <fdpio.h>

int main() {
    // Initialize
    if (fdpio_init() != 0) {
        printf("Failed to initialize: %s\n", fdpio_error_string());
        return 1;
    }
    
    // Open file
    fdpio_handle_t* handle;
    if (fdpio_open("pelican://example.com/path/file.dat", O_RDONLY, &handle) != 0) {
        printf("Failed to open: %s\n", fdpio_error_string());
        return 1;
    }
    
    // Read data
    char buffer[1024];
    ssize_t bytes_read = fdpio_read(handle, buffer, sizeof(buffer));
    
    // Close
    fdpio_close(handle);
    fdpio_cleanup();
    
    return 0;
}
```

## Fork behaviour

v3 starts no background threads. Each thread owns one libcurl handle tagged with a fork generation; a `pthread_atfork` child handler bumps the generation, and handles from before the fork are abandoned in the child (never cleaned up, so nothing is sent on the parent's sockets). Open URL file descriptors hold no curl state, so a process may use URLs, `fork()`, and keep using both the inherited descriptors and new URLs in the child. This removes the v2 restriction inherited from XrdCl.

## Upgrading from 2.x

The package is `libfdpio` again (it was `libfdpio2` for 2.x): depend on `libfdpio >=3`, link `-lfdpio` (pkg-config `fdpio`), and include from `include/fdpio/`. The functions and their signatures are the same, so code needs no change, only a rebuild.

`XRD_*` variables are ignored; `xrootd` and `xrdcl-pelican-fdp` are no longer needed. URL writes now return `ENOTSUP`.

## License

Apache 2.0 License (see LICENSE file)
