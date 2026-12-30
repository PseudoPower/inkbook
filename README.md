# InkBook (`inkbook`)

> 面向 **墨水屏（E-Ink）阅读器** 与资源受限 MCU（**ESP32-S3 / ESP32-S31**）的纯 C11 开源电子书技术栈：同构嵌套二进制格式库（`libikb`）、零浮点横排排版与软光栅引擎（`libreader`）、桌面仿真阅读器（`ikb-reader` / `ikb-render`）及零转码工具链。

`InkBook` 采用 **`.ikb` 整书容器（`IKB1`）+ `.ikc` 同构单章原子块（`IKC1`）** 双后缀设计，从底层统一「在线阅读按章流式缓存、断点续传、边读边下」与「本地单文件整书传书、离线归档」两类场景，并确保 macOS / Linux 桌面仿真器与嵌入式墨水屏固件共享同一份 C11 排版与光栅化内核。

---

## 核心特性

- **严格单向四层架构，核心零外部依赖**
  - `Layer 1 (libs/ikb)` 与 `Layer 2 (libs/reader)` 核心源码仅依赖 C11 标准头（`<stdint.h>`、`<stddef.h>`、`<stdbool.h>`、`<string.h>`），不依赖 `zlib`、`cJSON`、LVGL、FreeType 或任何 OS API。
  - 所有核心函数满足 **`< 512 B` 单函数栈预算**（桌面构建默认开启 `-Wframe-larger-than=512` 强制门禁），适配 MCU 小栈任务。
- **`.ikc` / `.ikb` 同构嵌套与零转码互转**
  - `.ikc`（`IKC1`）所有内部偏移均严格相对于本块起点 `0` 自包含；`.ikb`（`IKB1`）按 4 字节对齐直接原样嵌入若干 `IKC1` 切片，并支持缺章占位（`HAS_MISSING_CHAPTERS`）与缺图后续修复标记（`SOURCE_MISSING` / `HAS_MISSING_IMAGES`）。
  - 多份 `.ikc` 合并为 `.ikb`（或从 `.ikb` 拆出 `.ikc`）仅需 **4 KiB 恒定拷贝缓冲 + `N × 32 B` 索引缓冲**，无需解压重编、无需改写任何章内偏移、无需重算章内 CRC。
- **四级按需 CRC-32 与 `crc32_combine` 流式写出**
  - 采用 16 项 nibble 查表 IEEE 802.3 CRC-32（仅 64 B 静态常量表），分级保护 `IKB1` 头、元数据/封面/目录/章表、`IKC1` 章头、`[0x40 .. meta_text_size)` 结构正文段以及每张图片 Blob。
  - 打开大体积整书或单章均不做全盘扫描；写端内置纯 C `ikb_crc32_combine()`（GF(2) 矩阵合并），支持纯顺序流式写出（无需目标流支持回读 `read_at`）。
- **开章零读图 + E-Ink 原生灰度图像编码**
  - 开章仅读取 `IKC1` 前半段 `[0 .. meta_text_size)` 即可拿到全部结构表、正文与插图宽高（`enc_w / enc_h`），图片像素按页懒加载（内置 4 槽单章 LRU 解码缓存）。
  - 原生支持 **`I4`（4 bpp，16 阶灰阶直通 GC16 墨水屏面板，默认首选）**、`I2`、`I1`、`L8` 像素格式，正交搭配按行独立无状态 `PackBits` RLE 或零堆工作区 `LZ4_RAW` 块压缩（严格遵循官方块尾 5/12 字节规则，可直接与官方 `liblz4` 互操作），同时支持 `JPEG` / `PNG` 直通并由宿主注入解码器。
- **零浮点中英文图文混排与唯一字形定位核**
  - 断行逐个读取字符，仅保留当前行和上一行的断行信息。排版结果按行数与页数增长。
  - `rd_layout_t` 零正文拷贝（每行/块仅 24 B `rd_item_t`），全程纯整数运算（零浮点指令）。
  - 完整实现 **CJK 避头尾禁则（Kinsoku）**、最多 `0.35 em` 标点悬挂、`——` / `……` 不可分割序列、段末孤字 3 项守卫、UAX #14 西文断词与 `U+00AD` 软连字符、中英边界微间距（`cjk_latin_gap`）以及 **Bresenham 纯整数两端对齐**（词间空格上限 `+0.5 em`，空洞 `> 0.35` 自动回退左对齐）。
  - 支持 6 级标题（含 Keep-with-next 孤行保护）、嵌套引用块、代码块、`U+2028` 段内软换行、水平分隔线、零宽旁路脚注（`①..⑳` / `[注1]`）、单行多张行内小图与块级/满屏插图。
  - 支持 `TEXT_VERBATIM` 云端 UTF-16 等长偏移换算，以及 **连续缩放字号零漂移锚点**（`anchor_offset` 仅在翻页/跳转时更新，重排只读不改）。
  - 排版测宽、内置 `L8 / I4 / I1` 软光栅器与外部绘制原语回调（`rd_draw_ops_t`）三方严格共用唯一行内定位实现 `rd_shape_line()`。

---

## 仓库目录结构

```text
inkbook/
├── CMakeLists.txt                # 双模式构建：桌面端全栈构建 / ESP_PLATFORM 自动注册 ESP-IDF 组件
├── Kconfig                       # ESP-IDF 组件配置（CONFIG_INKBOOK_WITH_READER）
├── idf_component.yml             # ESP-IDF 组件清单（esp32s3, esp32s31）
├── libs/
│   ├── ikb/                      # 【Layer 1】纯 C11 零依赖二进制格式与编解码库 (libikb)
│   │   ├── include/ikb/          # ikb_types.h / ikb_codec.h / ikb_chapter.h / ikb_book.h
│   │   ├── src/                  # CRC-32+combine / PackBits / LZ4_RAW / 像素缩放与抖动 / IKC1 / IKB1
│   │   └── port/                 # 可选 POSIX stdio/内存 IO 适配、原子落盘与开机恢复扫描（不进固件构建）
│   └── reader/                   # 【Layer 2】纯 C11 零依赖横排排版与软光栅引擎 (libreader)
│       ├── include/reader/       # rd_types.h / rd_source.h / rd_font.h / rd_layout.h / rd_render.h / rd_session.h
│       └── src/                  # UTF-8 / Kinsoku 断行 / 分页 / rd_shape 唯一定位 / 软光栅 / 阅读会话状态机
├── tools/                        # 【Layer 3b】命令行转换、检视与零转码打包工具
│   ├── txt2ikb.c                 # 零依赖：UTF-8 TXT 章节识别、空行折叠、段落边界拆章 -> .ikb
│   ├── epub2ikb.c                # EPUB 2/3 -> .ikb（自研流式 XHTML 状态机 + I4 降采样压缩）
│   ├── ikb_inspect.c             # 零依赖：结构检视、全量四级 CRC 校验 (--verify) 与内容解包 (--extract)
│   └── ikb_merge.c               # 零依赖：多份 .ikc 零转码打包 (--pack) / 从 .ikb 零转码拆章 (--split)
├── apps/reader/                  # 【Layer 3a】默认参考阅读器
│   ├── font_builtin.c/.h         # 内置确定性点阵回退字体（无外置 TTF 亦可排版预览与单测）
│   ├── font_ttf.c/.h             # 基于 stb_truetype 的 TTF/OTF 矢量字体与 LRU 字模缓存适配
│   ├── image_stb.c/.h            # 基于 stb_image 的 JPEG/PNG 按需灰度解码器适配
│   ├── main_render.c             # ikb-render：零窗口依赖无头渲染 CLI（导出 PNG/PGM + 阶段耗时报告）
│   └── main_sdl.c                # ikb-reader：SDL2 桌面墨水屏交互仿真阅读器（默认 684×1216）
├── third_party/                  # 单头文件库（miniz / stb_*），严格限制仅由 epub2ikb 与 apps/reader 使用
├── tests/                        # 纯 C 离线单测、确定性变异 Fuzz 与无头 SDL2 桩测试
│   ├── test_codec.c              # 编解码、像素打包抖动与系统 liblz4 交叉互操作测试
│   ├── test_format.c             # IKC1/IKB1 规范布局、零转码合并、缺章缺图、篡改/截断测试
│   ├── test_reader.c             # 避头尾、断词、两端对齐、图文脚注、TEXT_VERBATIM、锚点缩放测试
│   ├── test_converters.c         # TXT/EPUB 转换、逐字节确定性与全链路校验测试
│   ├── test_sdl_reader.c         # 基于 tests/sdl_stub/SDL.h 的 ikb-reader 全交互无头回归测试
│   ├── fuzz/                     # fuzz_codec / fuzz_ikc / fuzz_ikb（支持 ctest 确定性语料与原生 libFuzzer）
│   └── testdata/                 # Golden .ikc / .ikb 样本与期望渲染 PGM 基线
└── docs/                         # 架构规范、评审记录、实施计划与外部集成文档
```

---

## 构建与测试指南（macOS / Linux）

### 1. 环境依赖

- **基础构建**：仅需支持 **C11** 的编译器（Clang / GCC）与 **CMake >= 3.16**。`third_party/`（`miniz` 与 `stb_*`）已随仓库内置，无需安装系统级 `zlib`、`libpng`、`libjpeg` 或 `libxml2`。
- **可选 SDL2（用于桌面窗口阅读器 `ikb-reader`）**：
  - macOS（Homebrew）：`brew install sdl2`
  - Ubuntu / Debian：`sudo apt install libsdl2-dev`
  - 若当前机器未安装 SDL2，`CMakeLists.txt` 会自动输出提示并跳过 `ikb-reader` 窗口二进制，其余所有核心库、CLI 工具、无头渲染器 `ikb-render` 以及包含无头 SDL2 桩测试 `test_sdl_reader` 在内的全部测试均照常编译运行。

### 2. 标准构建与全量单测

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### 3. 开启 AddressSanitizer + UndefinedBehaviorSanitizer（推荐开发/CI 使用）

```sh
cmake -S . -B build-asan -DIKB_SANITIZE=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

### 4. 构建原生 libFuzzer 目标（可选）

当使用自带 `libclang_rt.fuzzer` 的 Clang 工具链（如 Homebrew LLVM 或 Linux Clang）时，可开启 `-DIKB_FUZZ=ON` 编译持续模糊测试目标：

```sh
cmake -S . -B build-fuzz -DCMAKE_C_COMPILER=clang -DIKB_FUZZ=ON
cmake --build build-fuzz -j
./build-fuzz/fuzz_ikb tests/testdata -max_total_time=60
```

### 5. CMake 构建选项一览

| 选项 | 默认值 | 说明 |
|---|---:|---|
| `IKB_BUILD_TOOLS` | `ON` | 构建 `txt2ikb`、`epub2ikb`、`ikb-inspect`、`ikb-merge` 命令行工具 |
| `IKB_BUILD_APPS` | `ON` | 构建 `ikb-render` 及（检测到 SDL2 时的）`ikb-reader` |
| `IKB_BUILD_TESTS` | `ON` | 构建全部单元测试、确定性变异 Fuzz 运行器与 `test_sdl_reader` |
| `IKB_SANITIZE` | `OFF` | 全局开启 `-fsanitize=address,undefined` 内存与未定义行为检测 |
| `IKB_FUZZ` | `OFF` | 构建原生 `-fsanitize=fuzzer,address,undefined` libFuzzer 可执行目标 |

---

## CLI 工具与参考阅读器使用手册

所有写出文件的工具均默认遵循 **确定性构建**（相同输入与参数产出逐字节一致的文件，不自动写入当前墙钟时间戳；可通过环境变量 `SOURCE_DATE_EPOCH` 或 `--timestamp <UNIX_SEC>` 显式写入 `CREATED_AT`），并通过 POSIX `.tmp -> fflush + fsync -> rename -> dir fsync` 原子发布落盘。

### 1. `txt2ikb` — 纯文本转 `.ikb`

自动检测并校验 UTF-8 文本，启发式识别中英文卷/章/节标题生成多级目录，折叠多余空行，使用 `LZ4_RAW` 压缩正文。默认按 `512 KiB` 上限优先在段落边界拆章。单个正文段落超限时，按完整 UTF-8 字符拆分。若上限连一个字符或完整标题都放不下，工具会报错。传入 `--max-chapter-bytes 0` 可关闭拆章。

```sh
./build/txt2ikb novel.txt -o novel.ikb \
    --title "三体" \
    --author "刘慈欣" \
    --lang zh-CN \
    --max-chapter-bytes 524288
```

常用参数：`--book-id <ID>`、`--encoding <auto|utf8|gb18030|gbk|utf16le|utf16be>`（默认 `auto` 自动检测 UTF-8 / UTF-16 BOM / GB18030）、`--raw-text`（正文不压缩，适合超低延迟直接映射）、`--keep-blank-lines`（保留章内空行）、`--timestamp <UNIX_SEC>`。

### 2. `epub2ikb` — EPUB 电子书转 `.ikb`

解析 EPUB 2/3 `OPF`、多级目录（优先 EPUB 3 `nav.xhtml`，自动回退 `toc.ncx`）与封面，经自研流式 XHTML 状态机提取标题、引用、代码块、行内样式、旁路脚注与行内/块级插图，将图片高质量下采样至目标宽度并编码为 E-Ink 原生 `I4` 16 阶灰度（自动在 `LZ4_RAW`、`PackBits`、`RAW` 中择体积最小者落盘）：

```sh
# 默认推荐：最大图宽 640px，16 阶 I4 灰度无预抖动（由阅读端或 GC16 面板直接呈现）
./build/epub2ikb book.epub -o book.ikb

# 针对固定 684px 视口（正文宽 612px）预做 Floyd-Steinberg 抖动或直通原图
./build/epub2ikb book.epub -o book_612.ikb --image-width 612 --image-fmt i4 --dither fs
./build/epub2ikb book.epub -o book_lite.ikb --no-images
```

常用参数：`--title <TITLE>`、`--author <AUTHOR>`、`--image-width <PX>`（默认 `640`）、`--image-fmt <i4|i2|i1|l8|passthrough>`（默认 `i4`）、`--dither <none|bayer|fs>`（默认 `none`）、`--max-chapter-bytes <BYTES>`、`--raw-text`、`--no-images`。

### 3. `ikb-inspect` — 容器检视、全量 CRC 校验与解包

支持同时检视 `.ikb` 整书与独立 `.ikc` 单章文件：

```sh
# 打印头部、TLV 元数据、多级 TOC、章节索引表及压缩率汇总
./build/ikb-inspect book.ikb

# 执行严格全量四级 CRC-32、规范布局、flags 一致性、镜像字段与 UID 唯一性校验
./build/ikb-inspect book.ikb --verify

# 解包全部章节 UTF-8 正文与插图（原生灰度图导出为 .pgm，直通图导出为 .jpg/.png）
./build/ikb-inspect book.ikb --verify --extract ./extracted_book
```

### 4. `ikb-merge` — `.ikc <-> .ikb` 零转码打包与拆章

用于验证或执行流式缓存单章 `.ikc` 与整书 `.ikb` 之间的零转码互转（支持缺章占位条目）：

```sh
# 从整书 .ikb 零转码拆出全部独立 .ikc 单章文件
./build/ikb-merge --split book.ikb --out-dir ./chapters_out

# 将多份 .ikc 单章（及尚未下载的缺章占位）零转码合并为整书 .ikb
./build/ikb-merge --pack --out merged.ikb \
    --title "流式缓存示例书" --author "InkBook" --cover cover.pgm \
    --chapter ./chapters_out/ch_0000_uid101.ikc --chapter-title "第一章 开篇" \
    --chapter ./chapters_out/ch_0001_uid102.ikc --chapter-title "第二章 图文混排" \
    --missing 103:4096                          --chapter-title "第三章 待下载章节" \
    --verify-all
```

也可通过 `--toc <ch_idx>:<text_offset>:<level>:<title>` 精确注入任意层级的段内多级目录。

### 5. `ikb-render` — 无头页面光栅化与性能基准 CLI

零图形环境依赖，直接调用 `libreader` 将任意章节/页码光栅化为 `.png` 或 `.pgm`，并输出微秒级分阶段耗时（`open / read / layout / img / raster`）与本页脚注列表，适合自动化排版回归与固件渲染对齐：

```sh
./build/ikb-render book.ikb \
    --chapter 0 --page 0 \
    --font /path/to/MiSans-Regular.ttf --size 28 \
    --width 684 --height 1216 \
    --fmt i4 \
    --out page0.png
```

支持输入独立 `.ikc` 文件，以及 `--uid <CHAPTER_UID>`、`--image-mode <0..3>`、`--no-justify` 等参数。

### 6. `ikb-reader` — SDL2 桌面墨水屏交互仿真阅读器

与嵌入式墨水屏固件 100% 共享 `rd_session_t` 与 `rd_raster_page()` 软光栅输出，支持直接打开 `.ikb` 整书或独立 `.ikc` 单章文件：

```sh
./build/ikb-reader book.ikb \
    --font /path/to/MiSans-Regular.ttf \
    --size 28 \
    --width 684 --height 1216 \
    --scale 0.75 \
    --fmt i4
```

#### `ikb-reader` 键盘与鼠标交互速查表

| 按键 / 鼠标操作 | 功能说明 |
|---|---|
| `→` / `PageDown` / `Space` / 滚轮向下 / 左键点击窗口**右侧 1/3** | 向后翻页（到达章末时自动无缝衔接到下一章首页） |
| `←` / `PageUp` / 滚轮向上 / 左键点击窗口**左侧 1/3** | 向前翻页（到达章首时自动排版并定位到上一章末页） |
| `T` | 打开 / 关闭**多级目录（TOC）弹层**（按 `level × 2 em` 缩进并高亮当前所在小节；`↑ / ↓ / PageUp / PageDown` 或滚轮浏览，`Enter` 或鼠标左键点击条目精准跳转，`T` / `Esc` 关闭） |
| `+`（或 `=` / 小键盘 `+`） | 动态增大正文字号 `+2 px`（上限 `72 px`），遵循非漂移锚点重排 |
| `-`（或小键盘 `-`） | 动态减小正文字号 `-2 px`（下限 `12 px`），反复缩放后回到原字号页首零漂移 |
| `I` | 循环切换插图显示模式：`ALL`（全部显示）→ `INLINE`（仅行内小图）→ `ALT`（仅显示 `alt` 占位框）→ `HIDDEN`（完全隐藏） |
| `N` | 打开 / 关闭**本页脚注弹层**（自动折行并保留注释内 `U+2028` 软换行；长注释支持 `↑ / ↓` 与滚轮滚动，`N` / `Esc` 关闭） |
| `B` | 实时切换软光栅帧缓冲位深预览：`L8`（256 阶灰度）→ `I4`（16 阶 GC16 墨水屏原生灰阶）→ `I1`（1-bit 纯黑白二值抖动） |
| `G` | 开关**排版调试框与底部耗时 HUD**（绘制正文安全边距框、行框/插图框/分隔线包围盒，以及章节进度、刷新波形提示 `FAST/GC16` 与 `open / read / layout / img / raster` 微秒耗时） |
| `Esc` | 若目录或脚注弹层处于打开状态则关闭弹层；无弹层时安全退出阅读器 |
| `Q` / 关闭窗口 | 立即释放全部资源并退出阅读器 |

---

## ESP-IDF 嵌入式组件集成指南（ESP32-S3 / ESP32-S31）

本仓库根目录自带 `idf_component.yml`、`Kconfig` 与双模式 `CMakeLists.txt`，可直接放入 ESP-IDF 工程的 `components/inkbook` 目录使用：

1. **纯净组件隔离**：当检测到 `ESP_PLATFORM` 时，`CMakeLists.txt` 仅编译 `libs/ikb/src/*.c`（以及 `Kconfig` 中 `CONFIG_INKBOOK_WITH_READER=y` 默认开启时的 `libs/reader/src/*.c`），自动排除 `libs/ikb/port/`、`third_party/`、`tools/`、`apps/` 与 `tests/`，零宿主头文件污染。
2. **裁剪选项（`menuconfig`）**：
   - `Component config -> InkBook -> Build libreader horizontal layout and rasterizer engine`（`CONFIG_INKBOOK_WITH_READER`，默认 `y`）：若固件仅需读写 `.ikb`/`.ikc` 或执行流式缓存零转码合并，可关闭该项以仅编译 `libikb`。
3. **宿主平台注入接口**：
   - **`ikb_io_t`（无状态随机访问 IO）**：`read_at(ctx, offset, buf, n)` 不持有游标状态，多个切片 `ikc_reader_t` 可共享同一 `ikb_io_t`（FatFS `FIL` 适配器内部用互斥锁包装 `f_lseek + f_read` 即可）；写文件遵循 `docs/design.md` §6.3 的 `.tmp` / `.bak` 掉电安全协议。
   - **`ikb_alloc_t` 与 `ikb_limits_t`**：可将章节正文缓冲、排版数组与 4bpp 帧缓冲定向分配至外部 PSRAM（如 `heap_caps_malloc(size, MALLOC_CAP_SPIRAM)`），并通过 `ikb_limits_t` 设置单章软上限（MCU 推荐 `512 KiB ~ 1 MiB`）防范畸形文件 OOM。
   - **`rd_font_t` / `rd_face_t` 与可选 `rd_image_decoder_t`**：将固件的字库引擎（外部预渲染位图字库或矢量字体缓存）封装为 `measure_advance` 与 `get_glyph` 回调（分页阶段仅调用 `measure_advance`，不触发字模光栅），按需注入硬件/轻量 JPEG 解码器（如 `esp_jpeg` / `TJpgDec`），并将 `rd_fb_t` 设为 `IKB_PIX_I4`（`684×1216` 仅约 `406 KiB`）即可直接把 `rd_session_raster_page()` 的输出送入 EPD 墨水屏驱动。

```c
/* MCU 端最小化阅读会话接入示意 */
ikb_reader_t book;
ESP_ERROR_CHECK(ikb_open(&book, &fatfs_io, &mcu_limits) == IKB_OK ? ESP_OK : ESP_FAIL);

rd_ikb_source_t ikb_src;
rd_source_t source;
rd_source_from_ikb(&ikb_src, &book, &psram_alloc, &source);

rd_session_cfg_t cfg;
rd_session_cfg_default(&cfg);
cfg.source                = &source;
cfg.font                  = &firmware_font;
cfg.image_decoder         = &tjpgd_decoder; /* 可选：仅直通 JPEG/PNG 时触发 */
cfg.alloc                 = &psram_alloc;
cfg.scratch_alloc         = &psram_alloc;
cfg.layout_cfg.viewport_w = 684;
cfg.layout_cfg.viewport_h = 1216;
cfg.layout_cfg.base_size_px = 28;

rd_session_t sess;
rd_session_open(&sess, &cfg, &saved_pos /* {chapter_uid, text_offset} */);

rd_fb_t epd_fb = {
    .pixels = epd_i4_framebuffer,
    .width  = 684,
    .height = 1216,
    .stride = (684 + 1) / 2,
    .fmt    = IKB_PIX_I4,
};
rd_session_raster_page(&sess, &epd_fb);
/* 根据 rd_session_get_page_info() 返回的 refresh_hint 选择 FAST 或 GC16 波形刷屏 */

/* 退出阅读时，所有共享索引的会话都应先于内容源关闭。 */
rd_session_close(&sess);
rd_source_ikb_free(&ikb_src);
```

---

## 文档导航

- **[`docs/design.md`](docs/design.md)**：InkBook v1.0 正式冻结版系统设计与字节级二进制格式规范（含 `IKC1` / `IKB1` 字段定义、编解码规范、`libikb` / `libreader` 完整 C API 契约、CJK 禁则与两端对齐规格、MCU 栈与内存预算）
- **[`docs/integration-weread.md`](docs/integration-weread.md)**：外部在线流式阅读客户端与 ESP32-S31 墨水屏固件集成方案（含 `TEXT_VERBATIM` 云端 UTF-16 进度同步口径与按章原子缓存演进）
- **[`docs/implementation-plan.md`](docs/implementation-plan.md)**：分阶段实施拓扑与质量门禁验收标准
