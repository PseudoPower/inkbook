# InkBook (`inkbook`) 系统设计与格式规范 v1.0

> **项目定位**：一套面向 **MCU / 墨水屏（E-Ink）阅读器** 的纯 C11 开源电子书技术栈，包含零依赖二进制格式库（`libikb`）、零依赖横排阅读排版与软光栅引擎（`libreader`）、默认参考阅读器（`ikb-render` CLI 与 SDL2 桌面仿真阅读器 `ikb-reader`）以及纯 C 转换/打包工具链。

---

## 1. 背景、目标与非目标

### 1.1 要解决的问题

现有电子书格式在资源受限的墨水屏 MCU（如 ESP32-S3 / ESP32-S31 + SD 卡 FatFS）上存在典型痛点：

1. **EPUB / `.wrc` 解析重**：每次开章都要扫 ZIP Central Directory、跑 XHTML 词法清洗、重建标题/脚注/插图结构。
2. **彩色 JPEG/PNG 现场解码耗电耗内存**：开章时为了获知图片宽高做排版或一次性预解码，需要反复打开文件、软件跑 IDCT/inflate、缩放并转灰度，造成数百毫秒到数秒卡顿与数 MB PSRAM 峰值。
3. **纯文本快照（如 `.wrt`）丢失语义**：虽能单次顺序读秒开，但完全丢弃标题层级、脚注、引用、代码块、行内小图与插图。
4. **整书与单章缓存割裂**：在线阅读（如微信读书）需要按章流式缓存、断点续传、边读边下；本地传书与归档需要单文件整书容器。缺乏一种**底层同构、可零转码互转**的统一格式。
5. **排版与渲染难以跨端复用**：嵌入式固件直接调试断行、避头尾、图文混排与抖动效率低，缺乏能在 macOS/Linux 上与墨水屏像素级一致（WYSIWYG）运行的纯 C 核心阅读引擎。

### 1.2 核心设计目标

- **纯 C11，核心零外部依赖**：`libs/ikb` 与 `libs/reader` 仅依赖 C11 标准头（`<stdint.h>`、`<stddef.h>`、`<stdbool.h>`、`<string.h>`），不依赖 `zlib`、`cJSON`、LVGL、FreeType 或操作系统特定 API。
- **双后缀同构嵌套（`.ikb` 整书 + `.ikc` 单章）**：
  - `.ikc`（`IKC1`）为自包含的单章原子块，所有内部偏移均严格相对于本块起点 `0`；
  - `.ikb`（`IKB1`）为整书容器，直接逐字节原样嵌入若干 `IKC1` 块；
  - 多份 `.ikc` 合并成 `.ikb`（或从 `.ikb` 拆出 `.ikc`）**无需转码、无需改写任何内部偏移、无需重算 CRC**。
- **开章零读图 + 按页懒加载 + E-Ink 原生灰度编码**：
  - 开章仅需读取 `IKC1` 前半段（结构表 + 字符串池 + 正文），立刻拿到全部排版元信息与图片宽高；
  - 图片支持原生 `I1`/`I2`/`I4`（默认推荐，16 阶灰阶直映 GC16 面板）/`L8` + `PackBits` / `LZ4_RAW` 毫秒级零堆解码，同时保留 `JPEG`/`PNG` 直通能力供 MCU 低功耗展开。
- **分级分段 CRC-32**：任何读取路径只校验实际触碰到的区段，打开 50 MB 整书或单章均不会全文件扫描。
- **桌面与墨水屏 100% 同源排版**：`libreader` v1 将**横排中英文图文混排**打磨到极致，配合 SDL2 桌面仿真器 `ikb-reader` 实现所见即所得的排版调试与 CI 回归测试。

### 1.3 v1 非目标（Non-Goals）

- **不嵌入字体文件**：格式只描述语义与内容，不绑定任何字体、字号或屏幕分辨率。
- **不将整页预渲染位图作为主格式**：字号/行距/边距可变，页位图由阅读端在 RAM 中按需缓存当前页与相邻页。
- **不将排版缓存写入 `.ikb`/`.ikc`**：保持书籍文件不可变与设备无关；若宿主需要冷启动分页缓存或字宽表缓存，应由宿主/应用层放在独立易失缓存目录（如 `cache/layout/<book>.wrl` 或 `cache/font_adv/`）。
- **不做跨章共享图片池**：保证每个 `IKC1` 彻底自包含，维持 `.ikc ↔ .ikb` 零转码无损互转的绝对简洁性。
- **不内建 DRM/加密**：加密传输或授权原始包（如微信读书 `.wrz`）由上层协议库处理，解密后展开为明文 `.ikc`/`.ikb`。
- **v1 `libreader` 不含竖排排版**：`IKB1` Header 保留 `VERTICAL_RTL` 标志位，但 `libreader` v1 专注将横排中英图文混排做到极致，竖排留待 v2 扩展。

---

## 2. 系统分层与代码库结构

### 2.1 严格单向依赖分层

```mermaid
flowchart TB
    subgraph L1["Layer 1: libs/ikb (100% 纯 C11 零外部依赖)"]
        IKB["CRC-32 / PackBits / LZ4_RAW / 灰度像素与抖动 / IKC1 / IKB1 / 零转码合并"]
    end
    subgraph L2["Layer 2: libs/reader (100% 纯 C11 零外部依赖)"]
        RD["rd_source 内容源抽象 / rd_font 字体抽象 / CJK+Latin 横排分页 / 绘制指令 / 软光栅器 / rd_session"]
    end
    subgraph L3["Layer 3: apps/ & tools/ (仅此层可使用 third_party 单头文件 C 库或可选 SDL2)"]
        TOOLS["tools/: ikb-inspect / ikb-merge / txt2ikb / epub2ikb"]
        APPS["apps/reader/: ikb-render (无头 PNG/PGM) + ikb-reader (SDL2 桌面仿真器)"]
    end
    subgraph HOST["外部嵌入式宿主 (例如 weread-firmware / ESP32-S31)"]
        ESP["ESP-IDF 组件引入 libs/ikb (+ 可选 libs/reader)，接入 FatFS / PSRAM / EPD 驱动"]
    end

    L2 --> L1
    TOOLS --> L1
    APPS --> L2
    HOST --> L2
```

### 2.2 仓库目录组织

```text
inkbook/
├── CMakeLists.txt                # 双模式构建：检测 ESP_PLATFORM 时自动注册为 ESP-IDF 组件（仅编 libs/）
├── idf_component.yml             # ESP-IDF 组件清单 (esp32s3, esp32s31)
├── docs/
│   └── design.md                 # 本文档：完整设计、格式规范与 API 契约
│
├── libs/
│   ├── ikb/                      # 【层 1】纯 C11 零依赖格式库 (libikb)
│   │   ├── include/ikb/
│   │   │   ├── ikb_types.h       # 错误码、枚举、公开结构体、ikb_io_t / ikb_alloc_t / ikb_limits_t
│   │   │   ├── ikb_codec.h       # CRC-32、PackBits、LZ4_RAW、I1/I2/I4/L8 打包解包与抖动
│   │   │   ├── ikb_chapter.h     # IKC1 读写接口（独立 .ikc 与 .ikb 切片共用）
│   │   │   ├── ikb_book.h        # IKB1 读写接口与 .ikc -> .ikb 零转码流式合并器
│   │   │   └── ikb_stdio.h       # 可选 POSIX FILE* 与内存缓冲 IO 适配器
│   │   └── src/
│   │       ├── ikb_internal.h    # 小端显式读写、64-bit 防溢出校验、对齐宏
│   │       ├── ikb_crc32.c       # 16 项 nibble 查表 IEEE CRC-32
│   │       ├── ikb_packbits.c    # PackBits RLE 编解码
│   │       ├── ikb_lz4.c         # 纯 C11 LZ4 Raw Block 编解码
│   │       ├── ikb_pixel.c       # I1/I2/I4/L8 打包/扩展、4x4 Bayer & Floyd-Steinberg 抖动
│   │       ├── ikb_chapter.c     # IKC1 序列化、校验与零拷贝视图加载
│   │       ├── ikb_book.c        # IKB1 读写、TLV、TOC、索引与零转码合并
│   │       └── ikb_stdio.c       # FILE* / 内存缓冲适配器
│   │
│   └── reader/                   # 【层 2】纯 C11 零依赖阅读排版与软光栅引擎 (libreader)
│       ├── include/reader/
│       │   ├── rd_types.h        # 布局配置、行/页/锚点结构、样式位、计时指标
│       │   ├── rd_source.h       # 统一内容源抽象（内置 .ikb 适配器 + 自定义 .ikc 流源）
│       │   ├── rd_font.h         # 极简字体抽象（measure_advance / get_glyph / prewarm）
│       │   ├── rd_layout.h       # 横排 CJK+Latin 避头尾断行、两端对齐、图文/脚注分页
│       │   ├── rd_render.h       # 抽象绘图原语回调 + 内置可选软光栅器（L8 / I1 帧缓冲）
│       │   └── rd_session.h      # 顶层阅读会话（翻页、跨章、进度%、页内脚注、图片缓存）
│       └── src/
│           ├── rd_internal.h
│           ├── rd_utf8.c         # 严格 UTF-8 标量解码与 UTF-8 <-> UTF-16 偏移换算
│           ├── rd_linebreak.c    # CJK 禁则表（避头/避尾）+ 西文连词断行
│           ├── rd_layout.c       # 横排图文混排分页器 + 孤行保护 + 锚点二分定位
│           ├── rd_raster.c       # 软件光栅化器（A8/I1 字模合成、装饰线、插图缩放贴图）
│           ├── rd_source_ikb.c   # 基于 libikb 的默认 .ikb / 单 .ikc 数据源
│           └── rd_session.c      # 阅读状态机与单页图片 LRU 缓存
│
├── apps/
│   └── reader/                   # 【层 3a】默认参考阅读器实现
│       ├── font_ttf.c            # 桌面 TTF 字体适配（基于 third_party/stb_truetype.h）
│       ├── font_builtin.c        # 极简 ASCII/测试点阵回退字体（无外置字体时也可跑单测/预览）
│       ├── main_render.c         # ikb-render：零窗口依赖 CLI，导出任意页 PNG/PGM + 耗时报告
│       └── main_sdl.c            # ikb-reader：SDL2 桌面墨水屏仿真阅读器（默认 684×1216）
│
├── tools/                        # 【层 3b】纯 C 命令行工具
│   ├── ikb_inspect.c             # 零依赖：打印头/元数据/目录/章表、全量 CRC 校验与压缩率统计
│   ├── ikb_merge.c               # 零依赖：多份 .ikc 零转码打包 .ikb / 从 .ikb 零转码拆 .ikc
│   ├── txt2ikb.c                 # 零依赖：TXT 章节识别、规范化、可配拆章 -> .ikb
│   └── epub2ikb.c                # EPUB -> .ikb（自研流式 XHTML 状态机 + third_party 解压/图库）
│
├── third_party/                  # 严禁被 libs/ 引用！仅 tools/epub2ikb 与 apps/reader 使用
│   ├── miniz.c / miniz.h         # 解标准 EPUB ZIP/DEFLATE
│   ├── stb_image.h               # 解源 EPUB 里的 JPEG/PNG
│   ├── stb_image_resize2.h       # 插图高质量下采样缩放
│   ├── stb_image_write.h         # ikb-render 输出 PNG 预览
│   └── stb_truetype.h            # 桌面 reader 加载 TTF/OTF 字体
│
└── tests/                        # 纯 C 离线单元测试（零外部依赖，ctest 一键全跑）
    ├── test_codec.c              # CRC-32 / PackBits / LZ4_RAW / 像素打包与抖动往返测试
    ├── test_format.c             # IKC1 / IKB1 读写、零转码合并、截断/越界/CRC 篡改测试
    └── test_reader.c             # 避头尾、两端对齐、软换行、行内/块级插图、脚注、锚点重排测试
```

### 2.3 构建与依赖隔离策略

- **桌面端（macOS / Linux）**：
  - `cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure`
  - 仅依赖 C11 编译器和 CMake；`third_party/` 单头文件公共域纯 C 代码随仓库分发，无需额外安装 `zlib`、`libpng`、`libjpeg`、`libxml2`。
  - `CMakeLists.txt` 通过 `find_package(SDL2 QUIET)` 自动检测 SDL2：检测到则构建 `ikb-reader`，未安装时自动跳过 GUI 目标，其余库、工具、无头 `ikb-render` 与全部单测照常构建。
- **嵌入式端（ESP-IDF 5.x / 6.x）**：
  - 顶层 `CMakeLists.txt` 检测 `ESP_PLATFORM` 后直接调用 `idf_component_register`，**仅编译 `libs/ikb/src/*.c`（及 Kconfig 可选的 `libs/reader/src/*.c`）**，完全排除 `third_party/`、`tools/` 与 `apps/`。
- **编译警示基线**：`libs/` 强制启用 `-std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion`（适当放宽显式安全转换）。

---

## 3. 全局二进制约定与零依赖编解码

### 3.1 基础数据约定

| 项目 | 约定 |
|---|---|
| 字节序 | 全格式**小端（Little-Endian）**，C 代码通过显式移位读写（不依赖未对齐强转或主机字节序） |
| 文本编码 | **UTF-8（无 BOM）**；正文禁止嵌入 `0x00`；推荐写入前剥离零宽格式字符、统一空白并验证标量合法性 |
| 换行语义 | 正文中唯一合法换行符为 `0x0A`（`\n`），默认表示**段落边界**；段内软换行（`<br/>`）用零长度 `Span(IKB_SPAN_SOFT_BREAK)` 标记，不写入 `0x1E`/`0x0B` 等非标准控制字节 |
| 对齐与填充 | 所有结构表、段偏移及图像 Blob 按 **4 字节对齐**（`IKB1` 头内所有 `u64` 按 **8 字节对齐**）；**所有对齐填充字节必须为 `0x00`**，确保相同输入产出逐字节一致的确定性文件 |
| 校验算法 | **IEEE 802.3 CRC-32**（多项式 `0xEDB88320`，初始值 `0xFFFFFFFF`，结果按位取反），采用 16 项 nibble 表实现（64 B 静态常量表，零 zlib 依赖） |

### 3.2 `PackBits` 字节 RLE 编解码（`IKB_CODEC_PACKBITS = 1`）

经典无状态字节级游程编码，解码器约 20 行 C11，**解码工作内存 0 字节**，支持无 PSRAM 的小 RAM MCU 逐行流式解码：

- 循环读取 1 字节有符号控制字 `c`（`int8_t`）：
  - `0 <= c <= 127`：字面串（Literal Run），紧跟 `c + 1` 个原始字节，原样复制到输出。
  - `-127 <= c <= -1`：重复串（Repeat Run），紧跟 `1` 个字节 `v`，连续输出 `1 - c`（即 `2..128`）个 `v`。
  - `c == -128`（`0x80`）：NO-OP，跳过。
- 安全规则：输入提前耗尽或输出即将超过 `raw_size` 时，立即返回 `IKB_ERR_FORMAT`。

### 3.3 `LZ4_RAW` 块编解码（`IKB_CODEC_LZ4_RAW = 2`）

采用标准 **LZ4 Raw Block 格式**（不含 LZ4 Frame 头/尾校验，因为外层已自带精确 `data_size`、`raw_size` 与 `CRC-32`）：

- 压缩流由若干顺序排列的 **Sequence** 组成：
  ```text
  [Token: 1B] [LitLenExt: 0..k B] [Literals: lit_len B] [Offset: 2B LE] [MatchLenExt: 0..m B]
  ```
- **解码规则**：
  1. 读 `token`：
     - `lit_len = token >> 4`。若 `lit_len == 15`，循环读取下一字节 `b` 并 `lit_len += b`，直至 `b < 255`。
     - 校验输入剩余 ≥ `lit_len` 且输出剩余 ≥ `lit_len`，复制 `lit_len` 个字面字节到输出 `op`。
     - **若此时输入已精确读完，解码正常结束**（最后一个 Sequence 必须以 Literals 结尾，无 Offset/Match）。
  2. 读 2 字节小端 `offset`（必须满足 `1 <= offset <= (op - dst_start)`，禁止 `offset == 0` 或越界回溯）。
  3. `match_len = (token & 0x0F) + 4`。若 `(token & 0x0F) == 15`，循环读取下一字节 `b` 并 `match_len += b`，直至 `b < 255`。
  4. 校验输出剩余 ≥ `match_len`，从 `op - offset` **按字节顺序逐字节复制到 `op`**（当 `offset < match_len` 时，重叠复制自然展开为周期重复，不得用 `memcpy` 破坏重叠语义）。
  5. 结束时必须满足 `op == dst_start + raw_size`，否则返回 `IKB_ERR_FORMAT`。
- **压缩器（纯 C11 写端）**：标准 LZ4 fast 算法，使用 4096 项（16 KiB 静态/临时表）哈希表匹配 4 字节前缀，仅约 100 行 C11；若压缩后体积 `>= raw_size`，写端自动退回 `IKB_CODEC_RAW`，绝不产生体积膨胀。
- **MCU 性能特征**：解码工作内存 **0 字节**（直接回溯输出缓冲）；ESP32-S31 上解压 15 KiB 正文约 `0.15 ms`，解压 120 KiB `I4` 图像约 `1–2 ms`。

### 3.4 E-Ink 灰度图像编码方案

将 **像素格式（`pixel_fmt`）** 与 **压缩算法（`codec`）** 正交解耦。所有原生像素格式遵循统一约定：
- **正亮度极性**：`0 = 纯黑`，最大值 = `纯白`；
- **行主序、MSB-first 紧凑打包**：每行字节数 `stride = (enc_w * bpp + 7) / 8`，行尾多余 bit 必须清 `0`。

| `pixel_fmt` | 名称 | 位深 | `stride` | 行内打包与转 `L8` 规则 | 适用场景 |
|---:|---|---:|---|---|---|
| `0` | `IKB_PIX_NONE` | — | `0` | 无像素数据，仅占位 | 缺图 / 无图精简版 |
| `1` | `IKB_PIX_I1` | 1 bpp | `(w + 7) / 8` | `bit7` 最左；`v ? 0xFF : 0x00` | 黑白线稿、扫描文字、已抖动二值图、DU/A2 快刷 |
| `2` | `IKB_PIX_I2` | 2 bpp | `(w + 3) / 4` | `bits[7:6]` 最左；`v * 85` | 4 阶灰度、高压缩简图 |
| `3` | `IKB_PIX_I4` | **4 bpp** | `(w + 1) / 2` | **高 4 位 = 偶数列 `x`，低 4 位 = 奇数列 `x+1`；`(v << 4) \| v`（即 `v * 17`）** | **默认首选**：1:1 匹配主流 E-Ink 面板 GC16 16 阶灰阶，体积较 `L8` 减半 |
| `4` | `IKB_PIX_L8` | 8 bpp | `w` | 1 字节/像素（`0x00..0xFF`） | 需由固件自行执行面板定制抖动 |
| `16` | `IKB_PIX_JPEG` | — | `0` | 原始 JPEG 字节直通（`codec` 必须为 `RAW`） | MCU 离线展开 `.wrz` 低功耗直通 / 彩图归档 |
| `17` | `IKB_PIX_PNG` | — | `0` | 原始 PNG 字节直通（`codec` 必须为 `RAW`） | MCU 直通 / 无损原图 |

**编码策略建议**：
- **PC 端 `epub2ikb`（常规插图/照片）**：下采样至目标框（默认最大宽 `640 px`，可配）→ 转 BT.601 亮度 `L8` → 4×4 Bayer 有序抖动或 Floyd-Steinberg 误差扩散量化至 `I4`（置 `IKB_IMG_DITHERED` 标志，提示显示端不再二次抖动）→ 比较 `LZ4_RAW` / `PACKBITS` / `RAW` 取最小者写入。
- **PC 端 `epub2ikb`（图表/公式/行内小图 `s-pic`）**：`I4` 或 `I1` + `min(LZ4_RAW, PACKBITS, RAW)`，保持笔画锐利无 JPEG 蚊式噪点。
- **MCU 端离线展开（如 WeRead `.wrz → .ikc`）**：直接 `JPEG`/`PNG`（`RAW`）直通落盘，同时把探测好的 `orig_w`/`orig_h` 与独立 `data_offset`/`data_crc32` 写入 `Images[]`，立即获得**开章零读图 + 按页懒解码**，不消耗板端转码 CPU。

---

## 4. `.ikc`（`IKC1`）单章原子块字节级规范

### 4.1 物理布局（所有偏移均相对 `IKC1` 起点 `0`）

```text
Offset (relative to IKC1 start = 0)
+-----------------------------------------------------------------------+ 0x00
| IKC1 Header (64 B, 固定)                                              |
|   [0x00..0x37] 头部元数据   -> header_crc32 覆盖此 56 B                |
|   [0x38..0x3B] header_crc32                                           |
|   [0x3C..0x3F] meta_text_crc32                                        |
+-----------------------------------------------------------------------+ 0x40
| Spans[]        (span_count     × 12 B)  ──┐                           |
| Footnotes[]    (footnote_count × 12 B)    │                           |
| Images[]       (image_count    × 40 B)    ├─ meta_text_crc32 覆盖此段  |
| StringPool     (str_pool_size B + pad4)   │  [0x40 .. meta_text_size) |
| Text           (text_disk_size B + pad4)──┘                           |
+-----------------------------------------------------------------------+ meta_text_size (4B aligned)
| Image Blob #0  (Images[0].data_size B + pad4) -> Images[0].data_crc32 |
| Image Blob #1  (Images[1].data_size B + pad4) -> Images[1].data_crc32 |
| ...                                                                   |
+-----------------------------------------------------------------------+ total_size (4B aligned)
```

### 4.2 `IKC1` Header（固定 64 字节）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `char[4]` | `magic` | `"IKC1"`（`0x49 0x4B 0x43 0x31`） |
| `0x04` | 2 | `u16` | `version` | `1` |
| `0x06` | 2 | `u16` | `flags` | bit0: `HAS_IMAGES`；bit1: `HAS_FOOTNOTES`；bit2: `HAS_SPANS`；bit3: `PAGE_IMAGES`（整页图/漫画）；bit4..15: 保留写 `0` |
| `0x08` | 4 | `u32` | `chapter_uid` | 稳定章节 UID（WeRead `chapter_uid` 或本地顺序编号 `0..N-1`） |
| `0x0C` | 4 | `u32` | `total_size` | 整个 `IKC1` 块总字节数（4 字节对齐） |
| `0x10` | 4 | `u32` | `meta_text_size` | 前半段 `[0 .. meta_text_size)` 字节长（4 字节对齐，`<= total_size`；无图时等于 `total_size`） |
| `0x14` | 4 | `u32` | `text_offset` | `Text` 段相对偏移（4 字节对齐） |
| `0x18` | 4 | `u32` | `text_raw_size` | 解压后 UTF-8 正文字节数（纯图章允许为 `0`） |
| `0x1C` | 4 | `u32` | `text_disk_size` | 磁盘存储的 `Text` 字节数（`RAW` 时等于 `text_raw_size`） |
| `0x20` | 1 | `u8` | `text_codec` | `0 = IKB_CODEC_RAW`（设备端 `.ikc` 默认）；`2 = IKB_CODEC_LZ4_RAW`（PC 端 `.ikb` 默认） |
| `0x21` | 1 | `u8` | `reserved0` | 必须为 `0` |
| `0x22` | 2 | `u16` | `span_count` | `Spans[]` 条数 |
| `0x24` | 2 | `u16` | `footnote_count` | `Footnotes[]` 条数 |
| `0x26` | 2 | `u16` | `image_count` | `Images[]` 条数 |
| `0x28` | 4 | `u32` | `str_pool_offset` | `StringPool` 相对偏移（4 字节对齐；`str_pool_size == 0` 时可为 `0`） |
| `0x2C` | 4 | `u32` | `str_pool_size` | `StringPool` 有效字节数（不含末尾对齐填充） |
| `0x30` | 4 | `u32` | `char_count_utf16` | 正文 UTF-16 码元总数（可选，未计算写 `0`；用于快速校验云端进度） |
| `0x34` | 4 | `u32` | `reserved1` | 必须为 `0` |
| `0x38` | 4 | `u32` | `header_crc32` | `Header[0x00 .. 0x38)` 共 56 字节的 IEEE CRC-32 |
| `0x3C` | 4 | `u32` | `meta_text_crc32` | `[0x40 .. meta_text_size)` 全段（含表、串池、正文及末尾 0 填充）的 IEEE CRC-32 |

> 注：`text_codec` 直接复用 §3 的 `ikb_codec_t` 枚举值（`0 = RAW`, `2 = LZ4_RAW`），避免两套编码编号混淆。

### 4.3 三张定长结构表（紧接 `0x40` 排列，天然 4 字节对齐）

表起始偏移隐式确定：
- `spans_off = 0x40`
- `footnotes_off = 0x40 + span_count * 12`
- `images_off = footnotes_off + footnote_count * 12`

#### (1) `Spans[]`（12 字节/条，按 `(text_offset ASC, length DESC)` 排序）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `text_offset` | 解压后 `Text` 中的 UTF-8 字节起始偏移（必须位于码点边界） |
| `0x04` | 4 | `u32` | `length` | UTF-8 字节长度（点锚点写 `0`） |
| `0x08` | 1 | `u8` | `kind` | 见下表；**未知 `kind` 必须静默忽略** |
| `0x09` | 1 | `u8` | `arg` | 类型参数（标题级别/对齐/引用深度等，无用写 `0`） |
| `0x0A` | 2 | `u16` | `flags` | 保留写 `0` |

| `kind` | 名称 | `length` | `arg` 含义 |
|---:|---|---|---|
| `1` | `IKB_SPAN_HEADING` | `> 0` | 标题层级 `1..6` |
| `2` | `IKB_SPAN_SOFT_BREAK` | `0` | 标记 `Text[text_offset]` 处的 `\n` 为段内软换行（`<br/>`） |
| `3` | `IKB_SPAN_QUOTE` | `> 0` | 引用块嵌套层级 `1..n` |
| `4` | `IKB_SPAN_CODE_BLOCK` | `> 0` | 代码块（保留缩进与空白、禁用两端对齐） |
| `5` | `IKB_SPAN_ALIGN` | `> 0` | `0=默认, 1=左对齐, 2=居中, 3=右对齐` |
| `6` | `IKB_SPAN_HR` | `0` | 水平分隔线锚点 |
| `16` | `IKB_SPAN_BOLD` | `> 0` | 加粗 |
| `17` | `IKB_SPAN_ITALIC` | `> 0` | 斜体 / 强调 |
| `18` | `IKB_SPAN_UNDERLINE` | `> 0` | 下划线 |
| `19` | `IKB_SPAN_STRIKE` | `> 0` | 删除线 |
| `20` | `IKB_SPAN_INLINE_CODE` | `> 0` | 行内代码 |
| `21` | `IKB_SPAN_SUP` | `> 0` | 上标 |
| `22` | `IKB_SPAN_SUB` | `> 0` | 下标 |

#### (2) `Footnotes[]`（12 字节/条，按 `text_offset ASC` 排序）

脚注以旁路锚点存放，不篡改原始 `Text` 字节流：

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `text_offset` | 正文 UTF-8 字节锚点 |
| `0x04` | 4 | `u32` | `str_offset` | 注释文本在 `StringPool` 中的相对偏移 |
| `0x08` | 2 | `u16` | `str_len` | 注释文本字节长度（不含 NUL） |
| `0x0A` | 2 | `u16` | `flags` | 保留写 `0` |

#### (3) `Images[]`（40 字节/条，按 `text_offset ASC` 排序）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `text_offset` | 插图在 `Text` 中的 UTF-8 字节锚点 |
| `0x04` | 2 | `u16` | `orig_w` | 原图宽度（px；未知写 `0`） |
| `0x06` | 2 | `u16` | `orig_h` | 原图高度（px；未知写 `0`） |
| `0x08` | 2 | `u16` | `enc_w` | 编码存储像素宽（px；`PIX_NONE` 写 `0`） |
| `0x0A` | 2 | `u16` | `enc_h` | 编码存储像素高（px；`PIX_NONE` 写 `0`） |
| `0x0C` | 2 | `u16` | `stride` | 原始像素行字节数（`JPEG`/`PNG`/`NONE` 写 `0`） |
| `0x0E` | 1 | `u8` | `pixel_fmt` | 见 §3.4 |
| `0x0F` | 1 | `u8` | `codec` | 见 §3.2–§3.3 |
| `0x10` | 2 | `u16` | `flags` | bit0: `IS_INLINE`（行内小图）；bit1: `DITHERED`（已抖动勿二次抖动）；bit2: `FULL_PAGE`（满屏铺满）；bit3: `TRANSPARENT_WHITE`（透明底已合白） |
| `0x12` | 2 | `u16` | `alt_len` | `alt` 在 `StringPool` 中长度（`0` 为无） |
| `0x14` | 4 | `u32` | `alt_offset` | `alt` 在 `StringPool` 中相对偏移 |
| `0x18` | 4 | `u32` | `data_offset` | Blob 相对 `IKC1` 起点偏移（4B 对齐，`>= meta_text_size`；无图写 `0`） |
| `0x1C` | 4 | `u32` | `data_size` | Blob 磁盘有效字节数（不含末尾对齐填充） |
| `0x20` | 4 | `u32` | `raw_size` | 解压后字节数（原生像素必须等于 `stride * enc_h`；`RAW`/`JPEG`/`PNG` 等于 `data_size`） |
| `0x24` | 4 | `u32` | `data_crc32` | `[data_offset .. data_offset + data_size)` 的 IEEE CRC-32 |

### 4.4 单章正文上限三层策略

- **格式规范**：不设硬上限（`u32` 容纳）。
- **读端 `libikb`**：由调用方通过 `ikb_limits_t` 自由配置（桌面默认 `16 MiB` 或不限；ESP32 固件按 PSRAM 预算传入 `512 KiB` 或 `1 MiB`），防范畸形文件 OOM。
- **写端转换器（`txt2ikb`/`epub2ikb`）**：提供 `--max-chapter-bytes`，**默认 `512 KiB`**（约 17 万汉字，99.9% 正常章节不触发，仅在段落边界自动拆分无目录大 TXT 或畸形合集章），传 `0` 关闭自动拆章。

---

## 5. `.ikb`（`IKB1`）整书容器字节级规范

### 5.1 物理布局

推荐**元数据前置布局**（方便书架快速读取、封面预览与 SD 顺序读）；因 Header 记录了各区段 64-bit 显式偏移，也合法支持流式生成时将 `TOC + Chapter Index` 写于文件尾部再回写 96 B Header：

```text
Offset (absolute file offset)
+-----------------------------------------------------------------------+ 0x00
| IKB1 Header (96 B, 固定)             -> header_crc32 覆盖前 92 B       |
+-----------------------------------------------------------------------+ meta_offset (4B aligned)
| Metadata (TLV 序列)                  -> meta_crc32                     |
+-----------------------------------------------------------------------+ cover_offset (可选, 4B aligned)
| Cover (16 B 头 + 图像载荷)           -> cover_crc32                    |
+-----------------------------------------------------------------------+ toc_offset (可选, 4B aligned)
| TOC Entries (toc_count × 16 B) + TOC StringPool -> toc_crc32          |
+-----------------------------------------------------------------------+ index_offset (4B aligned)
| Chapter Index (chapter_count × 32 B) -> index_crc32                   |
+-----------------------------------------------------------------------+ chapters[0].offset (4B aligned)
| Embedded IKC1 #0 (与独立 0.ikc 逐字节等价, 4B 对齐)                    |
| Embedded IKC1 #1 (与独立 1.ikc 逐字节等价, 4B 对齐)                    |
| ...                                                                   |
+-----------------------------------------------------------------------+ file_size
```

### 5.2 `IKB1` Header（固定 96 字节，全字段自然对齐）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `char[4]` | `magic` | `"IKB1"`（`0x49 0x4B 0x42 0x31`） |
| `0x04` | 2 | `u16` | `version` | `1` |
| `0x06` | 2 | `u16` | `flags` | bit0: `HAS_COVER`；bit1: `HAS_TOC`；bit2: `PAGE_IMAGES`；bit3: `VERTICAL_RTL`；bit4..15: 保留写 `0` |
| `0x08` | 4 | `u32` | `chapter_count` | 章节数（`>= 1`） |
| `0x0C` | 4 | `u32` | `toc_count` | 目录条目数（无目录写 `0`） |
| `0x10` | 8 | `u64` | `file_size` | 完整 `.ikb` 预期总字节数（打开时校验防截断） |
| `0x18` | 8 | `u64` | `meta_offset` | Metadata 区绝对偏移 |
| `0x20` | 4 | `u32` | `meta_size` | Metadata 区字节长 |
| `0x24` | 4 | `u32` | `meta_crc32` | Metadata 区 CRC-32 |
| `0x28` | 8 | `u64` | `cover_offset` | Cover 区绝对偏移（无封面写 `0`） |
| `0x30` | 4 | `u32` | `cover_size` | Cover 区总字节长（含 16 B 头；无封面写 `0`） |
| `0x34` | 4 | `u32` | `cover_crc32` | Cover 区 CRC-32 |
| `0x38` | 8 | `u64` | `toc_offset` | TOC 区绝对偏移（`toc_count == 0` 写 `0`） |
| `0x40` | 4 | `u32` | `toc_size` | TOC 区总字节长（条目 + TOC 串池） |
| `0x44` | 4 | `u32` | `toc_crc32` | TOC 区 CRC-32 |
| `0x48` | 8 | `u64` | `index_offset` | Chapter Index 区绝对偏移 |
| `0x50` | 4 | `u32` | `index_size` | 必须等于 `chapter_count * 32` |
| `0x54` | 4 | `u32` | `index_crc32` | Chapter Index 区 CRC-32 |
| `0x58` | 4 | `u32` | `reserved` | 必须为 `0` |
| `0x5C` | 4 | `u32` | `header_crc32` | `Header[0x00 .. 0x5C)` 共 92 字节的 IEEE CRC-32 |

### 5.3 Metadata 区（零 JSON 依赖的二进制 TLV）

顺序排列 `(u16 tag, u16 len, u8 val[len])` 直到恰好耗尽 `meta_size`，未知 `tag` 直接跳过：

| `tag` | 名称 | 值格式 |
|---:|---|---|
| `0x0001` | `IKB_META_TITLE` | UTF-8 书名 |
| `0x0002` | `IKB_META_AUTHOR` | UTF-8 作者 |
| `0x0003` | `IKB_META_LANG` | BCP-47 语言码（如 `zh-CN`、`en`） |
| `0x0004` | `IKB_META_BOOK_ID` | 稳定书籍 ID（如 WeRead `bookId` 或 UUID） |
| `0x0005` | `IKB_META_PUBLISHER` | 出版社 |
| `0x0006` | `IKB_META_ISBN` | ISBN 字符串 |
| `0x0007` | `IKB_META_SERIES` | 丛书 / 系列名 |
| `0x0008` | `IKB_META_DESCRIPTION` | 书籍简介 |
| `0x0009` | `IKB_META_SOURCE_VER` | 来源版本号（UTF-8 字符串） |
| `0x000A` | `IKB_META_CREATED_AT` | 生成时间（固定 8 字节 `u64` 小端 Unix 秒） |
| `0x000B` | `IKB_META_GENERATOR` | 生成工具名与版本（如 `epub2ikb/1.0`） |
| `0x8000+` | 私有扩展区 | 供上游业务自定义，标准阅读器忽略 |

### 5.4 Cover 封面区（16 B 头 + 载荷）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 2 | `u16` | `orig_w` | 原图宽 |
| `0x02` | 2 | `u16` | `orig_h` | 原图高 |
| `0x04` | 2 | `u16` | `enc_w` | 编码后宽 |
| `0x06` | 2 | `u16` | `enc_h` | 编码后高 |
| `0x08` | 2 | `u16` | `stride` | 原始像素行字节数（`JPEG`/`PNG` 写 `0`） |
| `0x0A` | 1 | `u8` | `pixel_fmt` | 同 §3.4 |
| `0x0B` | 1 | `u8` | `codec` | 同 §3.2–§3.3 |
| `0x0C` | 2 | `u16` | `flags` | 同 `Images[].flags` |
| `0x0E` | 2 | `u16` | `reserved` | `0` |
| `0x10` | `cover_size - 16` | `u8[]` | `data` | 图像载荷 |

### 5.5 TOC 多级目录区（16 B/条 + TOC StringPool）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `chapter_index` | 0-based 章节下标（`< chapter_count`） |
| `0x04` | 4 | `u32` | `text_offset` | 目标章内 UTF-8 锚点偏移（章首为 `0`） |
| `0x08` | 4 | `u32` | `title_offset` | 相对 TOC StringPool（起于 `toc_offset + toc_count * 16`）的字节偏移 |
| `0x0C` | 2 | `u16` | `title_len` | 标题 UTF-8 字节长 |
| `0x0E` | 1 | `u8` | `level` | 目录层级（`0` = 顶层卷/章，`1` = 二级节，以此类推） |
| `0x0F` | 1 | `u8` | `flags` | 保留写 `0` |

### 5.6 Chapter Index（固定 32 B/条）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 8 | `u64` | `offset` | 嵌入 `IKC1` 的绝对文件偏移（4 字节对齐） |
| `0x08` | 4 | `u32` | `size` | 嵌入 `IKC1` 字节总长（必须等于 `IKC1.total_size`） |
| `0x0C` | 4 | `u32` | `chapter_uid` | 镜像 `IKC1.chapter_uid` |
| `0x10` | 4 | `u32` | `text_raw_size` | 镜像 `IKC1.text_raw_size`（用于零读章精确算全书进度百分比） |
| `0x14` | 4 | `u32` | `char_count_utf16` | 镜像 `IKC1.char_count_utf16` |
| `0x18` | 2 | `u16` | `image_count` | 镜像 `IKC1.image_count` |
| `0x1A` | 2 | `u16` | `flags` | 镜像 `IKC1.flags` |
| `0x1C` | 4 | `u32` | `meta_text_crc32` | 镜像 `IKC1.meta_text_crc32` |

### 5.7 `.ikc` → `.ikb` 无损零转码流式合并流程

1. 写入 96 B 占位 Header → 顺序写入 `Metadata`、`Cover`、`TOC` 及 `chapter_count × 32 B` 占位 `Chapter Index`，记录各区偏移、长度与 CRC-32。
2. 对每个输入 `.ikc` 文件：
   - 读取并校验其 64 B `IKC1` Header（`header_crc32` + 边界检查 + 实际长度等于 `total_size`）；
   - 记录它在目标 `.ikb` 中的起始 `offset`（4B 对齐）及镜像字段到 `Chapter Index[i]`；
   - 使用固定 **4 KiB 栈/静态缓冲**将整个 `.ikc` 原样流式拷贝到目标 `.ikb`（可选同时校验 `meta_text_crc32`）；
   - **零正文解压、零图片解码、零内部偏移改写**。
3. 回写最终 `Chapter Index`（计算 `index_crc32`）与 96 B `IKB1` Header（填入 `file_size` 与 `header_crc32`），`fsync` 后原子 `rename` 发布。

---

## 6. 分级分段 CRC-32 校验与安全模型

```mermaid
flowchart TD
    L1["Level 1: 文件头自校验<br/>IKB1.header_crc32 (92 B) / IKC1.header_crc32 (56 B)"]
    L2["Level 2: 书籍元数据按需校验<br/>meta_crc32 / cover_crc32 / toc_crc32 / index_crc32"]
    L3["Level 3: 开章零读图校验<br/>IKC1.meta_text_crc32 (结构表 + 串池 + 正文)"]
    L4["Level 4: 单图懒加载校验<br/>Images[i].data_crc32 (翻到该页才读并校验)"]

    L1 -->|"先验头防畸形分配"| L2
    L2 -->|"书架只验 Meta+Cover<br/>目录只验 TOC+Index"| L3
    L3 -->|"信任表内每图偏移与 CRC"| L4
```

**强制安全校验清单**：
- **先验头再分配**：所有缓冲区大小分配均在 `header_crc32` 与 `ikb_limits_t` 校验通过之后执行。
- **64-bit 防溢出范围判断**：全部区段检查统一使用 `offset <= limit && size <= limit - offset`。
- **单图损坏容错**：若单张图片 `data_crc32` 或像素解码失败，仅返回该图错误并渲染 `alt` 占位，不影响本章文本与其他插图。
- **严格原子落盘**：所有写文件操作应先写 `.tmp` → `fflush` + `fsync` → `rename`，杜绝掉电半截文件污染书库。

---

## 7. `libikb` C11 零依赖 API 规范

### 7.1 抽象层与核心类型（`ikb_types.h`）

```c
typedef enum {
    IKB_OK = 0,
    IKB_ERR_INVALID_ARG = -1,
    IKB_ERR_IO          = -2,
    IKB_ERR_NOMEM       = -3,
    IKB_ERR_FORMAT      = -4,
    IKB_ERR_CRC         = -5,
    IKB_ERR_UNSUPPORTED = -6,
    IKB_ERR_NOT_FOUND   = -7,
    IKB_ERR_ABORTED     = -8,
    IKB_ERR_LIMIT       = -9
} ikb_err_t;

typedef struct {
    size_t (*read)(void *ctx, void *buf, size_t n);
    size_t (*write)(void *ctx, const void *buf, size_t n);
    bool   (*seek)(void *ctx, uint64_t offset);
    bool   (*size)(void *ctx, uint64_t *out_size);
    void  *ctx;
} ikb_io_t;

typedef struct {
    void *(*alloc)(void *ctx, size_t size);
    void  (*free)(void *ctx, void *ptr);
    void *ctx;
} ikb_alloc_t;

/* 读端安全预算：0 表示不设该项软上限；传 NULL 使用平台默认预算 */
typedef struct {
    uint32_t max_text_bytes;       /* 默认桌面 16 MiB；MCU 推荐传 512 KiB~1 MiB */
    uint32_t max_image_raw_bytes;  /* 默认 4 MiB */
    uint32_t max_meta_bytes;       /* 默认 256 KiB */
    uint32_t max_toc_bytes;        /* 默认 2 MiB */
    uint32_t max_chapters;         /* 默认 65535 */
} ikb_limits_t;
```

### 7.2 单章接口（`ikb_chapter.h`）

```c
/* 句柄轻量（< 160 B），可直接放栈上 */
ikb_err_t ikc_open_slice(ikc_reader_t *r, const ikb_io_t *io,
                         uint64_t base_offset, uint32_t slice_size,
                         const ikb_limits_t *limits);
ikb_err_t ikc_open(ikc_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits);

/* 开章主力接口：单次读取并校验 [0x40 .. meta_text_size)，不碰图片区；
 * RAW 文本零拷贝指向 owner_buf；LZ4_RAW 自动解压至独立段。 */
ikb_err_t ikc_load_meta_and_text(const ikc_reader_t *r, const ikb_alloc_t *alloc,
                                 void **out_owner_buf, ikc_chapter_view_t *out_view);

/* 懒加载单张图：校验 data_crc32，可取原始 Blob 或直接解压/转换为目标像素格式 (I4/L8/I1) */
ikb_err_t ikc_read_image_blob(const ikc_reader_t *r, const ikb_image_info_t *img,
                              void *out_blob, size_t out_cap);
ikb_err_t ikc_decode_image(const ikc_reader_t *r, const ikb_image_info_t *img,
                           const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt,
                           void *out_pixels, size_t out_cap);

/* 两阶段写出单章 .ikc（自动计算偏移、对齐填充与双级 CRC-32） */
ikb_err_t ikc_write(const ikb_io_t *dst, const ikc_build_meta_t *meta,
                    ikc_image_blob_cb emit_image, void *emit_ctx,
                    const ikb_alloc_t *scratch_alloc, ikc_header_t *out_hdr);
```

### 7.3 整书与零转码合并接口（`ikb_book.h`）

```c
ikb_err_t ikb_open(ikb_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits);
ikb_err_t ikb_read_meta(const ikb_reader_t *r, ikb_meta_cb cb, void *ctx);
ikb_err_t ikb_read_cover(const ikb_reader_t *r, ikb_cover_hdr_t *out_hdr,
                         void *out_blob, size_t out_cap);
ikb_err_t ikb_read_toc(const ikb_reader_t *r, ikb_toc_cb cb, void *ctx);

/* O(1) 章节定位与切片打开（返回的 ikc_reader_t 与独立 .ikc 完全一致） */
ikb_err_t ikb_get_chapter_entry(const ikb_reader_t *r, uint32_t index, ikb_chapter_entry_t *out);
ikb_err_t ikb_find_chapter_by_uid(const ikb_reader_t *r, uint32_t uid,
                                  uint32_t *out_index, ikb_chapter_entry_t *out);
ikb_err_t ikb_open_chapter(const ikb_reader_t *r, uint32_t index, ikc_reader_t *out_ch);

/* 流式零转码合并器（4 KiB 恒定拷贝缓冲） */
ikb_err_t ikb_merge_begin(ikb_merger_t *m, const ikb_io_t *dst,
                          const ikb_book_meta_buf_t *meta,
                          const ikb_cover_input_t *cover,
                          const ikb_toc_input_t *toc, uint32_t toc_count,
                          uint32_t expected_chapters, const ikb_alloc_t *alloc);
ikb_err_t ikb_merge_add_ikc(ikb_merger_t *m, const ikb_io_t *ikc_src);
ikb_err_t ikb_merge_finish(ikb_merger_t *m);
void      ikb_merge_abort(ikb_merger_t *m);
```

---

## 8. `libreader` 阅读与排版引擎详细设计（v1：极致横排中英图文混排）

`libreader` 是完全独立于 GUI 框架（不绑 LVGL / SDL）和字体引擎（不绑 FreeType / `stb_truetype`）的纯 C11 阅读内核，唯一依赖是 `libikb`。

### 8.1 内容源抽象（`rd_source.h`）

屏蔽「整书 `.ikb`」与「按章动态加载的 `.ikc` 流（如微信读书）」之间的差异：

```c
typedef struct {
    uint32_t chapter_uid;
    uint32_t text_raw_size;
    uint16_t flags;
} rd_chapter_meta_t;

typedef struct {
    uint32_t  (*chapter_count)(void *ctx);
    ikb_err_t (*chapter_meta)(void *ctx, uint32_t index, rd_chapter_meta_t *out);
    /* 打开第 index 章供 libreader 读取；对 .ikb 直接切片，对 WeRead 可按需读本地 .ikc 或触发拉取 */
    ikb_err_t (*open_chapter)(void *ctx, uint32_t index, ikc_reader_t *out_ch);
    void      (*close_chapter)(void *ctx, uint32_t index, ikc_reader_t *ch); /* 可选 */
    void     *ctx;
} rd_source_t;
```

- 内置 `rd_source_from_ikb(&ikb_reader)`：开箱即读整本 `.ikb`，自动计算全书总字节数与阅读百分比。
- 内置 `rd_source_from_ikc(&ikc_reader)`：开箱即读单个 `.ikc` 章节文件（单测、CLI 调试极方便）。

### 8.2 字体抽象（`rd_font.h`）

```c
typedef enum {
    RD_STYLE_NORMAL  = 0,
    RD_STYLE_BOLD    = 1u << 0,
    RD_STYLE_ITALIC  = 1u << 1,
    RD_STYLE_CODE    = 1u << 2,
    RD_STYLE_HEADING = 1u << 3,
    RD_STYLE_SUP     = 1u << 4,
    RD_STYLE_SUB     = 1u << 5
} rd_style_flags_t;

typedef struct {
    const uint8_t *bitmap;   /* A8 (0=透明, 255=纯黑) 或 I1 (MSB-first 1=着墨) */
    uint16_t width;
    uint16_t height;
    uint16_t stride;
    int16_t  bearing_x;      /* 左偏移 */
    int16_t  bearing_y;      /* 相对基线向上偏移 */
    int16_t  advance;        /* 水平步进 */
    uint8_t  is_a8;          /* 1 = 8-bit alpha，0 = 1-bit 位图 */
} rd_glyph_t;

typedef struct {
    int16_t line_height;     /* 标准行框高 (px) */
    int16_t ascent;          /* 基线到行顶距离 (px) */
    int16_t em_width;        /* 一个全角汉字宽度（用于首行 2em 缩进与中英混排微间距） */
    int16_t (*measure_advance)(void *ctx, uint32_t codepoint, uint8_t style_flags);
    bool    (*get_glyph)(void *ctx, uint32_t codepoint, uint8_t style_flags, rd_glyph_t *out);
    bool    (*prewarm)(void *ctx, const char *utf8, size_t len); /* 可选：给外置 TTF 批量预热用 */
    void   *ctx;
} rd_font_t;
```

- 分页阶段（`rd_layout`）**只调用 `measure_advance`**，完全不触发字模光栅化。
- 若宿主只有单一字重（如内置点阵字库），`libreader` 软光栅器会对 `RD_STYLE_BOLD` / `RD_STYLE_HEADING` 自动执行 1 px 横向 faux-bold 合成。

### 8.3 v1 横排中英图文混排规格（`rd_layout.h`）

#### (1) 布局配置 `rd_layout_cfg_t`

| 字段 | 说明 | 推荐默认 |
|---|---|---|
| `viewport_w`, `viewport_h` | 视口总宽高（含边距） | 如 `684 × 1216` |
| `margin_left/right/top/bottom` | 四周边距（px） | `36 / 36 / 40 / 40` |
| `line_gap` | 行间距（px） | `line_height * 0.35` |
| `para_gap` | 段落额外间距（px） | `line_height * 0.6` |
| `indent_em` | 段首缩进全角字数 | `2`（0 表示不缩进） |
| `letter_gap` | 额外字距（px） | `0` |
| `cjk_latin_gap` | 中英文/数字混排边界微间距（px） | `em_width / 5`（可设 `0` 关闭） |
| `justify` | 正文续行两端对齐开关 | `true` |
| `image_mode` | `0=全部显示`, `1=仅行内图`, `2=无图(显示 alt 占位)`, `3=无图(完全隐藏)` | `0` |
| `max_image_h` | 块级插图最大高度（`0` = 自动取正文区高度的 65%） | `0` |
| `footnote_style` | `0=圆圈数字 ①②…`, `1=[注1]`, `2=隐藏标记` | `0` |

#### (2) 块级与行内语义渲染规则

1. **普通段落**：
   - 首行缩进 `indent_em * em_width`；若源文本段首已以全角空格 `U+3000` 或双半角空格开头，则不再重复缩进。
   - 非页首段前插入 `para_gap`。
2. **软换行（`IKB_SPAN_SOFT_BREAK`）**：
   - 立即结束当前行，**不**在下一行插入 `para_gap`，**不**应用首行缩进，当前行**不**做两端对齐拉伸（完美呈现诗歌、书信、对联）。
3. **标题（`IKB_SPAN_HEADING`, level 1..6）**：
   - 不缩进、不两端对齐、应用 `RD_STYLE_HEADING | RD_STYLE_BOLD`、`level 1` 默认居中（或可配左对齐），段前加 `para_gap * 1.2`、段后加 `para_gap * 0.8`。
   - **孤行保护（Keep-with-next）**：若标题块落在当前页底部，下方已不足以容纳后续至少 1 行正文（且当前页并非空页），则将整个标题块整体推至下一页页首。
4. **引用块（`IKB_SPAN_QUOTE`）**：
   - 左侧额外缩进 `depth * (em_width)`，可用行宽相应收缩，渲染阶段在左侧绘制 2–3 px 竖直灰/黑装饰线。
5. **代码块（`IKB_SPAN_CODE_BLOCK`）**：
   - 使用 `RD_STYLE_CODE`，保留连续空格，禁用首行缩进与两端对齐，按字符硬折行，渲染阶段可绘浅灰背景框（L8 下 `0xEC` 浅灰，I1 下细边框）。
6. **水平分隔线（`IKB_SPAN_HR`）**：
   - 独立块行，水平居中绘制宽度 40% 的 1–2 px 细线。
7. **脚注（`Footnotes[]`）**：
   - 在 `footnote.text_offset` 处生成内联注标元素（如 `①`），参与断行宽度计算且与前字粘连（**脚注标不单独落于行首**，按避头标点规则处理）。
   - `rd_layout_page_footnotes()` 零拷贝返回本页出现的所有脚注列表。
8. **行内小图（`IKB_IMG_IS_INLINE`）与块级插图**：
   - **行内小图**：按 `orig_w / orig_h` 等比缩放至高度 `<= line_height * 1.2`（宽 `<= em_width * 4`），作为行内原子元素与文字同行混排、垂直居中对齐；行尾放不下时整图折到下一行。
   - **块级插图**：独立成块，按可用宽与 `max_image_h` 等比缩放并水平居中（小图不强行过度放大）；当前页剩余高度不足且非页首时自动换页；整页图模式（`PAGE_IMAGES` / `FULL_PAGE`）忽略边距直接适配整个 `(viewport_w, viewport_h)`。

#### (3) 中英文断行（CJK Kinsoku）与两端对齐算法

- **避头标点（行首禁则）**：`，。！？；：、》」』】）〕〉…—·％‰.,!?;:)]}` 及脚注角标。当下一个字符为避头标点且超出当前行宽时：
  - 优先允许极小超限容差（约 `0.35 * em_width` 标点挤压/半宽悬挂），若仍超限则将前一安全断点处的字连同该标点一并推至下行。
- **避尾标点（行尾禁则）**：`《「『【（〔〈￥$([{` 禁止滞留行尾，强制随下一个字折入下行。
- **西文连词不断词**：连续 ASCII 字母/数字/撇号/连字符视为一个不可分割的 Word；行尾放不下整个 Word 时整词折入下行；仅当单个 Word 宽度超过整行可用宽度时，才在字符边界硬切。
- **整数两端对齐**：仅对自动折行的正文续行生效（段末、软换行、标题、代码块、居中/右对齐行关闭）。将剩余像素 `slack = avail_w - used_w` 优先分摊至词间空格，再通过 Bresenham 整数累加均匀分摊至字符间隙（当 `slack > avail_w * 0.35` 如超长西文单词折行留出大空洞时，自动放弃拉伸避免极丑大字距）。

#### (4) 稳定锚点与低内存数据结构

- `rd_layout_t` **不复制任何正文字符串**，仅保存定长数组：
  - `rd_item_t items[]`：每行/每块固定 ~24 B（`text_offset`, `text_len`, `x`, `y`, `w`, `h`, `kind`, `flags`, `image_index`, `extra_px`）。
  - `uint32_t page_starts[]`：每页在 `items[]` 中的起始下标。
- 10,000 字普通章节约 400 行，`rd_layout_t` 总内存占用仅 **~10 KiB**！
- **重排锚点恢复**：调字号/换字体/改边距重新 `rd_layout_build()` 后，调用 `rd_layout_page_at(&layout, anchor_utf8_offset)` 对 `page_starts` 做 `O(log P)` 二分查找，精确回到原句子所在页。

### 8.4 双层渲染管线（`rd_render.h`）

1. **下层：绘制原语回调 `rd_draw_ops_t`**（适合接 LVGL / GPU / 自定义驱动）：
   - `on_text_run(x, y, utf8, len, style_flags, justify_slack_px, ctx)`
   - `on_rect(x, y, w, h, gray_l8, filled, ctx)`
   - `on_image(x, y, draw_w, draw_h, image_index, const ikb_image_info_t *info, ctx)`
2. **上层：内置纯 C11 软件光栅化器 `rd_raster_page()`**（推荐用于墨水屏与桌面仿真器）：
   - 帧缓冲抽象 `rd_fb_t`：`{ uint8_t *pixels; uint16_t width, height, stride; ikb_pixel_fmt_t fmt; /* L8 或 I1 */ }`。
   - 仅解码**当前页出现的插图**（内部带小容量单章已解码图片缓存，如最近 2–4 张，避免相邻翻页重复解图）。
   - 支持 **纯整数缩放**（`enc_w/enc_h → draw_w/draw_h`：整数双线性用于 `L8`/`I4` 未抖动图，最近邻用于 `I1` 或已置 `DITHERED` 标志的图以保留锐利抖动点阵）。
   - 抗锯齿文字与 `I1` 二值模式均由纯整数运算完成，无浮点依赖，单页 `684×1216` 光栅化耗时控制在个位数至十余毫秒级。

---

## 9. 默认参考阅读器实现与 CLI 工具设计

### 9.1 `ikb-render`（无头 CLI 渲染器，零图形库依赖）

```sh
ikb-render book.ikb --chapter 0 --page 0 --font MiSans.ttf --size 28 \
           --width 684 --height 1216 --fmt l8 --out page0.png
```

- 直接复用 `libikb + libreader`，将指定页面光栅化为 PNG 或 PGM，并打印 `open / read / layout / img / raster` 精确耗时与本页脚注摘要。
- 用作排版回归测试与自动化视觉对比基线（CI 无需显示器即可运行）。

### 9.2 `ikb-reader`（SDL2 桌面墨水屏仿真阅读器）

```sh
ikb-reader book.ikb --font MiSans.ttf --size 28 --width 684 --height 1216 --scale 0.75
```

- **后端**：SDL2，将 `libreader` 软光栅出的 `L8` / `I1` 帧缓冲直接上传至 SDL Texture 渲染，**与 ESP32 墨水屏共享 100% 相同的排版与光栅代码**。
- **交互设计**：
  - `← / →` 或鼠标点左/右三分之一区域翻页（跨章自动衔接）；
  - `T` 打开/关闭多级目录列表并跳转；
  - `+ / -` 动态调整字号，实时验证 `rd_layout_page_at()` 锚点无漂移重排；
  - `I` 循环切换插图模式（全部 / 仅行内 / 无图占位 / 无图隐藏）；
  - `N` 弹出查看当前页全部脚注；
  - `B` 切换 `L8`（16 阶灰度模拟）与 `I1`（纯黑白二值）渲染预览；
  - `G` 开关调试叠层（页边距框、行框、插图框及底部 `read / layout / img / raster` 耗时 HUD）。

### 9.3 纯 C 命令行工具集（`tools/`）

| 工具 | 外部依赖 | 核心能力 |
|---|---|---|
| `ikb-inspect` | 零依赖 | 解析并打印 `.ikb`/`.ikc` Header、Metadata TLV、多级 TOC、Chapter Index、每图格式/压缩率，以及 `--verify` 全量 4 级 CRC 校验 |
| `ikb-merge` | 零依赖 | `--pack` 将多份 `.ikc` + 目录/元数据/封面零转码拼成 `.ikb`；`--split` 从 `.ikb` 零转码拆出全部 `.ikc` |
| `txt2ikb` | 零依赖 | UTF-8 TXT 章节启发式识别、段落规范化、默认 `512 KiB` 段落边界拆章（`--max-chapter-bytes` 可配）、LZ4 压缩输出 `.ikb` |
| `epub2ikb` | 仅 `third_party/` 单头文件 | `miniz` 解包 EPUB → 自研轻量流式 XHTML 状态机提取 `Spans`/`Footnotes`/`Images` → `stb_image`/`stb_image_resize2` 下采样转 `I4` 抖动 + `min(LZ4, PackBits, RAW)` → 输出 `.ikb` |

---

## 10. ESP32-S3 / ESP32-S31 资源预算与系统集成

### 10.1 典型内存与栈预算（MCU 端）

| 模块/操作 | 栈占用 | 堆 / PSRAM 峰值 | 说明 |
|---|---:|---:|---|
| `ikb_open` / `ikc_open` | < 256 B | 0 B | 仅读 96 B / 64 B 头并验 CRC |
| `ikc_load_meta_and_text`（30 KiB 章节） | < 384 B | ~30 KiB（RAW）或 ~48 KiB（LZ4 临时读入） | 零图片 I/O，校验完毕释放压缩缓冲 |
| `ikc_decode_image`（`600×400 I4` → `L8`） | < 384 B | ~120 KiB（`I4`）或 ~240 KiB（`L8`） | 仅翻到含图页时单张触发，无 JPEG IDCT/PNG inflate 额外工作区 |
| `rd_layout_build`（30 KiB 章节） | < 512 B | ~10 KiB | 零文本拷贝，全为偏移/坐标数组 |
| `ikb_merge`（`.ikc` → `.ikb`） | < 512 B | 4 KiB 拷贝缓冲 + `N × 32 B` 索引 | 500 章索引仅 16 KiB |
| `rd_raster_page`（`684×1216`） | < 512 B | ~812 KiB（`L8`）或 ~102 KiB（`I1`） | 复用宿主现有单帧显示缓冲 |

### 10.2 与 `libweread` / `weread-firmware` 的演进衔接

1. **阶段 A（替换章节缓存格式）**：`libweread` 新增 `.wrz → .ikc` 离线展开路径，在 `weread-firmware` 中以单一 `.ikc` 取代当前并存的 `.wrc` + `.wrt` 双轨，消除重复存储与开章全量图片解码阻塞；同时在离线面板支持将已缓存的 `.ikc` 零转码一键合并导出为 `.ikb`。
2. **阶段 B（统一本地书库格式）**：固件本地阅读器新增 `.ikb` 格式支持，PC 端用 `epub2ikb`/`txt2ikb` 预转成 `.ikb` 拷入 SD 卡，彻底消除设备端解析 EPUB 与解码彩色大图的开销。
3. **阶段 C（统一阅读排版引擎）**：逐步将固件微信读书与本地阅读器的横排排版/软光栅管线收敛到 `libreader`，实现桌面 `ikb-reader` 与 470 实机排版逻辑单一代码源。

---

## 11. 分阶段实施路线图

| 阶段 | 交付内容 | 验收标准 |
|---|---|---|
| **M1: `libikb` 核心与基础 CLI** | `libs/ikb`（CRC-32、PackBits、LZ4_RAW、I1/I2/I4/L8 与抖动、IKC1/IKB1 读写与零转码合并）、`ikb-inspect`、`ikb-merge`、`test_codec`、`test_format` | C11 `-Wall -Wextra -Werror` 零警告通过；往返/零转码拼接/截断/越界/单字节 CRC 篡改测试 100% 通过；ESP-IDF 组件可独立编过 |
| **M2: `libreader` v1 与无头渲染** | `libs/reader`（`rd_source`、`rd_font`、CJK 避头尾、西文断词、两端对齐、块级/行内样式、脚注、行内/块级插图、软光栅器）、`ikb-render` CLI、`test_reader` | `ikb-render` 可将含标题/软换行/引用/代码块/脚注/行内图/插图的测试 `.ikb` 正确渲染为 PNG；字号变化后锚点定位零漂移 |
| **M3: 桌面 `ikb-reader` 与转换器** | `apps/reader/main_sdl.c`（SDL2 684×1216 仿真器）、`txt2ikb`、`epub2ikb` | 真实中文图文 EPUB 与长篇 TXT 可一键转 `.ikb`，在 `ikb-reader` 中流畅翻页、弹目录、调字号、查脚注、切换灰度/二值预览 |
| **M4: 嵌入式实机集成** | 接入 `libweread`（`.wrz → .ikc`）与 `weread-firmware`（ESP32-S31 实机 `WeReadPerf` 对比压测） | 图文书开章 `read + img` 耗时较 `.wrc` 显著下降，内存峰值可控 |
