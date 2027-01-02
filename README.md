# InkBook (`inkbook`)

> 面向 **墨水屏（E-Ink）阅读器** 与资源受限 MCU（**ESP32-S3 / ESP32-S31**）及 Linux / 树莓派的纯 C11 开源电子书二进制格式标准库（`libikb`）与零转码工具链。

`InkBook` 采用 **`.ikb` 整书容器（`IKB1`）+ `.ikc` 同构单章原子块（`IKC1`）** 双后缀设计，从底层统一「在线阅读按章流式缓存、断点续传、边读边下」与「本地单文件整书传书、离线归档」两类场景。

> **关联仓库**：跨平台排版引擎、软光栅器、运行时抽象层（PAL）与阅读器应用已拆分至独立仓库 **[`PseudoPower/ibreader`](https://github.com/PseudoPower/ibreader)**；`inkbook` 专注于纯粹、零依赖的格式编解码与转换工具。

---

## 核心特性

- **纯 C11 零外部依赖核心（`libikb`）**
  - `libs/ikb` 核心源码仅依赖 C11 标准头（`<stdint.h>`、`<stddef.h>`、`<stdbool.h>`、`<string.h>`），不依赖 `zlib`、`cJSON`、GUI 框架或任何 OS API。
  - 所有核心函数满足 **`< 512 B` 单函数栈预算**（桌面构建默认开启 `-Wframe-larger-than=512` 强制门禁），适配 MCU 小栈任务。
- **`.ikc` / `.ikb` 同构嵌套与零转码互转**
  - `.ikc`（`IKC1`）所有内部偏移均严格相对于本块起点 `0` 自包含；`.ikb`（`IKB1`）按 4 字节对齐直接原样嵌入若干 `IKC1` 切片，并支持缺章占位（`HAS_MISSING_CHAPTERS`）与缺图后续修复标记（`SOURCE_MISSING` / `HAS_MISSING_IMAGES`）。
  - 多份 `.ikc` 合并为 `.ikb`（或从 `.ikb` 拆出 `.ikc`）仅需 **4 KiB 恒定拷贝缓冲 + `N × 32 B` 索引缓冲**，无需解压重编、无需改写章内偏移、无需重算章内 CRC。
- **四级按需 CRC-32 与 `crc32_combine` 流式写出**
  - 采用 16 项 nibble 查表 IEEE 802.3 CRC-32（仅 64 B 静态常量表），分级保护 `IKB1` 头、元数据/封面/目录/章表、`IKC1` 章头、`[0x40 .. meta_text_size)` 结构正文段以及每张图片 Blob。
  - 打开大体积整书或单章均不做全盘扫描；写端内置纯 C `ikb_crc32_combine()`（GF(2) 矩阵合并），支持纯顺序流式写出。
- **开章零读图 + E-Ink 原生灰度图像编码**
  - 开章仅读取 `IKC1` 前半段 `[0 .. meta_text_size)` 即可拿到全部结构表、正文与插图宽高（`enc_w / enc_h`），图片像素按需懒加载。
  - 原生支持 **`I4`（4 bpp，16 阶灰阶）**、`I2`、`I1`、`L8` 像素格式，正交搭配按行独立无状态 `PackBits` RLE 或零堆工作区 `LZ4_RAW` 块压缩（可直接与官方 `liblz4` 互操作），同时支持 `JPEG` / `PNG` 直通。

---

## 仓库目录结构

```text
inkbook/
├── CMakeLists.txt                # 双模式：顶层/子模块 CMake 构建 & ESP_PLATFORM 自动注册 ESP-IDF 组件
├── idf_component.yml             # ESP-IDF 组件清单（esp32s3, esp32s31）
├── libs/ikb/                     # 纯 C11 零依赖二进制格式与编解码库 (libikb)
│   ├── include/ikb/              # ikb_types.h / ikb_codec.h / ikb_chapter.h / ikb_book.h
│   ├── src/                      # CRC-32+combine / PackBits / LZ4_RAW / 像素缩放与抖动 / IKC1 / IKB1
│   └── port/                     # 可选 POSIX stdio/内存 IO 适配、原子落盘与开机恢复扫描（不进固件构建）
├── tools/                        # 命令行转换、检视与零转码打包工具
│   ├── txt2ikb.c                 # UTF-8/UTF-16/GB18030 TXT 章节识别、空行折叠、段落拆章 -> .ikb
│   ├── epub2ikb.c                # EPUB 2/3 -> .ikb（自研流式 XHTML 状态机 + I4 降采样压缩）
│   ├── ikb_inspect.c             # 结构检视、全量四级 CRC 校验 (--verify) 与内容解包 (--extract)
│   └── ikb_merge.c               # 多份 .ikc 零转码打包 (--pack) / 从 .ikb 零转码拆章 (--split)
├── third_party/                  # 单头文件库（miniz / stb_image*），严格限制仅由 epub2ikb 与测试使用
├── tests/                        # 纯 C 离线单测与确定性变异 Fuzz
│   ├── test_codec.c              # 编解码、像素打包抖动与系统 liblz4 交叉互操作测试
│   ├── test_format.c             # IKC1/IKB1 规范布局、零转码合并、缺章缺图、篡改/截断测试
│   ├── test_converters.c         # TXT/EPUB 转换、逐字节确定性与全链路校验测试
│   ├── fuzz/                     # fuzz_codec / fuzz_ikc / fuzz_ikb
│   └── testdata/                 # Golden .ikc / .ikb 样本
└── docs/                         # 二进制规范与五仓集成文档
```

---

## 构建与测试（macOS / Linux）

```sh
# 标准构建与全量单测
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# 开启 AddressSanitizer + UndefinedBehaviorSanitizer
cmake -S . -B build-asan -DIKB_SANITIZE=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

作为子模块或 CMake 子目录（`add_subdirectory(external/inkbook EXCLUDE_FROM_ALL)`）引入其他项目时，`IKB_BUILD_TOOLS` 与 `IKB_BUILD_TESTS` 会自动默认关闭，仅导出 `inkbook::ikb`（及 POSIX 侧 `inkbook::ikb_port`）。在 ESP-IDF 下放入 `components/inkbook` 或 `EXTRA_COMPONENT_DIRS` 即可自动注册为 `inkbook` 组件。

---

## 文档

- [主规范](docs/design.md)：`.ikc` 与 `.ikb`
- [伴随文件格式](docs/companion-formats.md)：阅读进度、划线笔记、评论缓存、字典与生词注释
- [微信读书集成指南](docs/integration-weread.md)

---

## CLI 工具速查

- **`txt2ikb`**：`./build/txt2ikb novel.txt -o novel.ikb --title "书名" --author "作者"`（支持 `--encoding auto|utf8|gb18030|gbk|utf16le|utf16be`、`--max-chapter-bytes`、`--raw-text`）
- **`epub2ikb`**：`./build/epub2ikb book.epub -o book.ikb --image-width 640 --image-fmt i4`（支持 `--dither none|bayer|fs`、`--no-images`）
- **`ikb-inspect`**：`./build/ikb-inspect book.ikb --verify [--extract ./out_dir]`
- **`ecdict2ikd`**：`./build/ecdict2ikd ecdict.csv en-zh.ikd`，把 [ECDICT](https://github.com/skywind3000/ECDICT) 的 CSV 做成阅读器用的字典，格式见[伴随文件规范](docs/companion-formats.md)第 9 节。做好的文件放进存储卡的 `cartos/dict/`
- **`ikb-merge`**：`./build/ikb-merge --split book.ikb --out-dir ./chs` / `./build/ikb-merge --pack --out merged.ikb --chapter a.ikc ...`

---

## 许可证

本仓库以 [MIT 许可证](LICENSE) 发布。`third_party/` 中的代码沿用各自文件里的许可证。
