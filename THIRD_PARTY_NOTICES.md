# Third-party software

SaveTinker includes the following libraries. Their full license texts are in the files named here.

| Library | Use | License | Text |
|---|---|---|---|
| [Lua 5.4](https://www.lua.org) | Editor scripts | MIT | end of `third_party/lua/lua.h` |
| [Dear ImGui](https://github.com/ocornut/imgui) | Interface | MIT | `third_party/imgui/LICENSE.txt` |
| [nlohmann/json](https://github.com/nlohmann/json) | JSON | MIT | header of `third_party/nlohmann/nlohmann/json.hpp` |
| [miniz](https://github.com/richgel999/miniz) | zip, zlib | MIT | `third_party/miniz/LICENSE` |
| [Zstandard](https://github.com/facebook/zstd) | zstd | BSD-3-Clause | `third_party/zstd/LICENSE` |
| [stb_image, stb_image_write](https://github.com/nothings/stb) | Pictures | Public domain or MIT | end of `third_party/stb/stb_image.h` |
| [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) | QR codes | MIT | header of `third_party/qrcodegen/qrcodegen.hpp` |
| [quirc](https://github.com/dlbeer/quirc) | Reading QR codes with the 3DS camera | ISC | `third_party/quirc/LICENSE` |
| [doctest](https://github.com/doctest/doctest) | Tests only, not shipped | MIT | header of `third_party/doctest/doctest.h` |
| [Mozilla CA certificates](https://curl.se/docs/caextract.html) | Trusted https roots on 3DS | MPL 2.0 | `third_party/cacert/cacert.pem` |

The console and desktop builds also link libraries from their toolchains: SDL2 (zlib license), libcurl (curl
license), mbedTLS (Apache 2.0) on 3DS, Mesa on Switch, and libnx / libctru (ISC / zlib).
