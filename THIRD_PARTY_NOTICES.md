# 第三方组件声明 / Third-party notices

FolderPack 自身以 MIT 发布（见 `LICENSE`）。`third_party/` 下两个组件都是**公有领域**，
不引入任何 copyleft 义务：可以静态链接、可以随闭源程序分发、不需要公开你的修改。

## miniz 3.0.0 — public domain / Unlicense

- 上游：<https://github.com/richgel999/miniz>
- 文件：`third_party/miniz/`（`miniz.c`、`miniz_tdef.c`、`miniz_tinfl.c` 及头文件）
- 用途：「快速」压缩档的 deflate 编码，以及 stub 里所有 deflate 解压路径
- 许可：作者 Rich Geldreich 将其释入公有领域，等同 Unlicense。原文：

```
This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.

In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <https://unlicense.org>
```

## LZMA SDK 18.05 — public domain

- 上游：<https://www.7-zip.org/sdk.html>
- 文件：`third_party/lzma/`（`LzmaDec.c`、`LzmaEnc.c`、`LzFind.c`、`Bra86.c`、`Alloc.c` 及头文件）
- 用途：「标准 / 最大」压缩档的 LZMA 编解码器，以及 stub 的解压路径
- 许可：Igor Pavlov 释入公有领域，源码头部标注为 `Igor Pavlov : Public domain`（见 `third_party/lzma/7zVersion.h` 的 `MY_COPYRIGHT_PD`）

只用了 SDK 里的**单流编解码器**，没有使用 7z 归档容器格式。SDK 以单线程模式编译
（`-D_7ZIP_ST`），因此 `Threads.c` / `LzFindMt.c` 未被编入。

## 图标与图片

- `assets/app.ico`、`assets/stub.ico`、`assets/icon_preview.png`：由 `tools/make_icon.cpp`
  从零绘制生成，随本项目以 MIT 发布。
- `assets/wechat_qr.png`：公众号二维码，归发布方所有，不在 MIT 范围内（见 `LICENSE` 末段）。
- `tests/sample/` 里的测试素材（含 `data/random.bin`、`readme.txt`）为本项目自造，随 MIT 发布。
