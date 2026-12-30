# InkBook (`inkbook`) 系统设计与格式规范 v1.0（正式冻结版 / r4）

> **拆仓说明**　`inkbook` 面向 MCU 和墨水屏阅读器，维护零依赖的 C11 格式库 `libikb`、格式规范和转换工具。`libs/reader`、`apps/reader` 及对应测试已迁至 [ibreader](https://github.com/PseudoPower/ibreader)，参考程序现名为 `ibreader-render` 和 `ibreader`。下文保留 r4 冻结时的目录和命令名，当前构建方式见[本仓 README](../README.md) 和 [ibreader 架构文档](https://github.com/PseudoPower/ibreader/blob/main/docs/architecture.md)。

> **状态**：**v1.0 已于 2026-12-29 正式拍板冻结**（基于 r4，依据 [design-r3-review.md](design-r3-review.md) 完成三轮评审与修订）；分阶段实施计划见 [implementation-plan.md](implementation-plan.md)，特定在线服务集成细节见 [integration-weread.md](integration-weread.md)。变更摘要见 [§12](#12-修订记录与待决问题)。

---

## 0. 规范用语

- 本文中 **必须（MUST）/ 禁止（MUST NOT）/ 应当（SHOULD）/ 不应（SHOULD NOT）/ 可以（MAY）** 按 RFC 2119 理解。
- §3–§6 为**格式规范（规范性）**；§7–§11 为**实现设计（参考性）**，除非条文显式使用上述规范用语。
- 文中所有性能与内存数字，除特别注明“实测”外，均为**估算值**，将在 M4（§11）以实机数据替换。

---

## 1. 背景、目标与非目标

### 1.1 要解决的问题

现有电子书格式在资源受限的墨水屏 MCU（如 ESP32-S3 / ESP32-S31 + SD 卡 FatFS）上存在典型痛点：

1. **EPUB / 打包 XHTML 容器解析重**：每次开章都要扫 ZIP Central Directory、跑 XHTML 词法清洗、重建标题/脚注/插图结构。
2. **彩色 JPEG/PNG 现场解码耗电耗内存**：开章时为了获知图片宽高做排版或一次性预解码，需要反复打开文件、软件跑 IDCT/inflate、缩放并转灰度，造成数百毫秒到数秒卡顿与数 MB PSRAM 峰值。
3. **纯文本快照丢失语义**：虽能单次顺序读秒开，但完全丢弃标题层级、脚注、引用、代码块、行内小图与插图。
4. **整书与单章缓存割裂**：在线阅读客户端需要按章流式缓存、断点续传、边读边下；本地传书与归档需要单文件整书容器。缺乏一种**底层同构、可零转码互转**的统一格式。
5. **排版与渲染难以跨端复用**：嵌入式固件直接调试断行、避头尾、图文混排与抖动效率低，缺乏能在 macOS/Linux 上与墨水屏像素级一致运行的纯 C 核心阅读引擎。

### 1.2 核心设计目标

- **纯 C11，核心零外部依赖**：`libs/ikb/src` 与 `libs/reader/src` 的核心源文件仅依赖 C11 标准头（`<stdint.h>`、`<stddef.h>`、`<stdbool.h>`、`<string.h>`），不依赖 `zlib`、`cJSON`、LVGL、FreeType 或操作系统特定 API。可选的平台适配器位于 `libs/ikb/port/`，不属于核心，也不参与 ESP-IDF 构建。
- **双后缀同构嵌套（`.ikb` 整书 + `.ikc` 单章）**：
  - `.ikc`（`IKC1`）为自包含的单章原子块，所有内部偏移均严格相对于本块起点 `0`；
  - `.ikb`（`IKB1`）为整书容器，直接逐字节原样嵌入若干 `IKC1` 块；
  - 多份 `.ikc` 合并成 `.ikb`（或从 `.ikb` 拆出 `.ikc`）**无需转码、无需改写任何内部偏移、无需重算章内 CRC**。
- **开章零读图 + 按页懒加载 + E-Ink 原生灰度编码**：
  - 开章仅需读取 `IKC1` 前半段（结构表 + 字符串池 + 正文），即可拿到全部排版元信息与图片尺寸；
  - 图片支持原生 `I1`/`I2`/`I4`（默认推荐，16 阶灰阶对应 GC16 面板）/`L8` + `PackBits` / `LZ4_RAW` 零堆工作区解码；同时保留 `JPEG`/`PNG` 直通能力，由宿主注入的解码器在首次显示该页时解码（§8.4）。
- **分级分段 CRC-32**：任何读取路径只校验实际触碰到的区段，打开大体积整书或单章均不做全文件扫描。
- **桌面与墨水屏同源排版**：`libreader` v1 聚焦**横排中英文图文混排**；SDL2 桌面仿真器 `ikb-reader` 与固件共享同一份排版与光栅代码，用于所见即所得的排版调试与 CI 回归。

### 1.3 v1 非目标（Non-Goals）

- **不嵌入字体文件**：格式只描述语义与内容，不绑定任何字体、字号或屏幕分辨率。
- **不将整页预渲染位图作为主格式**：字号/行距/边距可变，页位图由阅读端在 RAM 中按需缓存当前页与相邻页。
- **不将排版缓存写入 `.ikb`/`.ikc`**：保持书籍文件不可变与设备无关；若宿主需要冷启动分页缓存或字宽表缓存，应由宿主/应用层放在独立易失缓存目录（如 `cache/layout/<book>.wrl` 或 `cache/font_adv/`）。
- **不做跨章共享图片池**：保证每个 `IKC1` 彻底自包含，维持 `.ikc ↔ .ikb` 零转码互转的简洁性。
- **不内建 DRM/加密**：加密传输或受保护的原始章节包由上层协议库处理，解密后展开为明文 `.ikc`/`.ikb`。
- **v1 `libreader` 不含竖排排版**：`IKB1` Header 保留 `VERTICAL_RTL` 标志位，v1 读端按横排降级显示，竖排留待 v2。
- **v1 不支持列表、表格、内部链接、着重号、ruby 注音**：相应 `kind` 编号已预留（§4.3），v1 写端不得产出。
- **不做复杂文字整形**：v1 按码点逐字测宽，不支持 kerning、连字、组合字符叠加定位与 emoji ZWJ 序列。

---

## 2. 系统分层与代码库结构

### 2.1 严格单向依赖分层

```mermaid
flowchart TB
    subgraph L1["Layer 1: libs/ikb (纯 C11 零外部依赖)"]
        IKB["CRC-32 / PackBits / LZ4_RAW / 灰度像素与抖动 / IKC1 / IKB1 / 零转码合并"]
    end
    subgraph L2["Layer 2: libs/reader (纯 C11 零外部依赖)"]
        RD["rd_source 内容源 / rd_font 字体 / CJK+Latin 横排分页 / rd_shape 字形定位 / 软光栅器 / rd_session"]
    end
    subgraph L3["Layer 3: apps/ & tools/ (仅此层可使用 third_party 单头文件 C 库或可选 SDL2)"]
        TOOLS["tools/: ikb-inspect / ikb-merge / txt2ikb / epub2ikb"]
        APPS["apps/reader/: ikb-render (无头 PNG/PGM) + ikb-reader (SDL2 桌面仿真器)"]
    end
    subgraph HOST["外部嵌入式宿主 (例如 ESP32-S3 / ESP32-S31 固件)"]
        ESP["ESP-IDF 组件引入 libs/ikb (+ 可选 libs/reader)，接入 FatFS / PSRAM / EPD 驱动 / JPEG 解码器"]
    end

    L2 --> L1
    TOOLS --> L1
    APPS --> L2
    HOST --> L1
    HOST --> L2
```

### 2.2 仓库目录组织

```text
inkbook/
├── CMakeLists.txt                # 双模式构建：检测 ESP_PLATFORM 时自动注册为 ESP-IDF 组件（仅编 libs/*/src）
├── Kconfig                       # ESP-IDF 组件选项（INKBOOK_WITH_READER：是否编译 libs/reader）
├── idf_component.yml             # ESP-IDF 组件清单 (esp32s3, esp32s31)
├── docs/
│   ├── design.md                 # 本文档：完整设计、格式规范与 API 契约
│   ├── design-review.md          # r1 → r2 设计评审意见与处理记录
│   ├── design-r2-review.md       # r2 → r3 设计评审意见与处理记录
│   ├── design-r3-review.md       # r3 → r4 设计评审意见与处理记录（含 libweread 源码核对）
│   └── integration-weread.md     # 外部在线阅读客户端集成参考（WeRead / ESP32-S31 固件）
│
├── libs/
│   ├── ikb/                      # 【层 1】纯 C11 零依赖格式库 (libikb)
│   │   ├── include/ikb/
│   │   │   ├── ikb_types.h       # 错误码、枚举、公开结构体、ikb_io_t / ikb_alloc_t / ikb_limits_t
│   │   │   ├── ikb_codec.h       # CRC-32（含 combine）、PackBits、LZ4_RAW、I1/I2/I4/L8 打包解包与抖动
│   │   │   ├── ikb_chapter.h     # IKC1 读写接口（独立 .ikc 与 .ikb 切片共用）与视图访问函数
│   │   │   └── ikb_book.h        # IKB1 读写接口、封面解码、索引校验与 .ikc -> .ikb 零转码合并器
│   │   ├── src/
│   │   │   ├── ikb_internal.h    # 小端显式读写、64-bit 防溢出校验、对齐宏
│   │   │   ├── ikb_crc32.c       # 16 项 nibble 查表 IEEE CRC-32 + GF(2) crc32_combine
│   │   │   ├── ikb_packbits.c    # PackBits RLE 编解码（按行独立）
│   │   │   ├── ikb_lz4.c         # 纯 C11 LZ4 Raw Block 编解码
│   │   │   ├── ikb_pixel.c       # I1/I2/I4/L8 打包/扩展、4x4 Bayer & Floyd-Steinberg 抖动、box 缩放
│   │   │   ├── ikb_chapter.c     # IKC1 序列化、规范布局校验与零拷贝视图加载
│   │   │   └── ikb_book.c        # IKB1 读写、TLV、TOC、索引、缺章占位与零转码合并
│   │   └── port/                 # 可选平台适配器（非核心；不参与 ESP-IDF 构建）
│   │       ├── ikb_stdio.h
│   │       └── ikb_stdio.c       # stdio FILE* / 内存缓冲 ikb_io_t 适配器 + POSIX 原子发布（§6.3）
│   │
│   └── reader/                   # 【层 2】纯 C11 零依赖阅读排版与软光栅引擎 (libreader)
│       ├── include/reader/
│       │   ├── rd_types.h        # 布局配置、行/页/锚点/位置结构、样式位、计时指标
│       │   ├── rd_source.h       # 统一内容源抽象（内置 .ikb 适配器 + 自定义 .ikc 流源）
│       │   ├── rd_font.h         # 字体抽象（rd_font_t 按样式解析 rd_face_t）
│       │   ├── rd_layout.h       # 横排 CJK+Latin 避头尾断行、两端对齐、图文/脚注分页
│       │   ├── rd_render.h       # 绘制原语回调 + 图片解码器注入 + 内置软光栅器（L8 / I4 / I1）
│       │   └── rd_session.h      # 顶层阅读会话（翻页、跨章、进度、锚点、脚注、图片缓存、刷新提示）
│       └── src/
│           ├── rd_internal.h
│           ├── rd_utf8.c         # 严格 UTF-8 标量解码与 UTF-8 <-> UTF-16 偏移换算
│           ├── rd_linebreak.c    # CJK 禁则表（避头/避尾/不可分割）+ 西文断词（UAX #14 子集）
│           ├── rd_layout.c       # 横排图文混排分页器 + 标题孤行保护 + 锚点二分定位
│           ├── rd_shape.c        # 行内字形与行内图定位：排版、光栅、回调三方共用的唯一实现
│           ├── rd_raster.c       # 软件光栅化器（A8/I1 字模合成、装饰线、插图缩放贴图）
│           ├── rd_source_ikb.c   # 基于 libikb 的默认 .ikb / 单 .ikc 数据源
│           └── rd_session.c      # 阅读状态机与单章图片 LRU 缓存
│
├── apps/
│   └── reader/                   # 【层 3a】默认参考阅读器实现
│       ├── font_ttf.c            # 桌面 TTF 字体适配（基于 third_party/stb_truetype.h）
│       ├── font_builtin.c        # 极简 ASCII/测试点阵回退字体（无外置字体时也可跑单测/预览）
│       ├── image_stb.c           # 基于 stb_image 的 JPEG/PNG rd_image_decoder_t 实现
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
│   ├── miniz.c / miniz.h         # 解标准 EPUB ZIP/DEFLATE（MIT）
│   ├── stb_image.h               # 解源 EPUB 里的 JPEG/PNG（公共域 / MIT 双许可）
│   ├── stb_image_resize2.h       # 插图高质量下采样缩放（同上）
│   ├── stb_image_write.h         # ikb-render 输出 PNG 预览（同上）
│   └── stb_truetype.h            # 桌面 reader 加载 TTF/OTF 字体（同上）
│
└── tests/                        # 纯 C 离线测试（零外部依赖，ctest 一键全跑）
    ├── test_codec.c              # CRC-32 / PackBits / LZ4_RAW / 像素打包与抖动往返测试
    ├── test_format.c             # IKC1 / IKB1 读写、规范布局、零转码合并、缺章、截断/越界/CRC 篡改测试
    ├── test_reader.c             # 避头尾、西文断词、两端对齐、软换行、插图、脚注、锚点重排测试
    ├── fuzz/                     # libFuzzer 入口（clang，-DIKB_FUZZ=ON）
    │   ├── fuzz_ikc.c
    │   ├── fuzz_ikb.c
    │   └── fuzz_codec.c
    └── testdata/                 # 规范一致性测试样本（golden .ikc/.ikb + 期望解析结果 + 期望渲染 PGM）
```

### 2.3 构建与依赖隔离策略

- **桌面端（macOS / Linux）**：
  - `cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure`
  - 仅依赖 C11 编译器和 CMake；`third_party/` 单头文件库随仓库分发（miniz 为 MIT，stb 系列为公共域 / MIT 双许可），无需额外安装 `zlib`、`libpng`、`libjpeg`、`libxml2`。
  - `CMakeLists.txt` 通过 `find_package(SDL2 QUIET)` 自动检测 SDL2：检测到则构建 `ikb-reader`，未安装时自动跳过 GUI 目标，其余库、工具、无头 `ikb-render` 与全部单测照常构建。
  - `-DIKB_FUZZ=ON`（需 clang）构建 `tests/fuzz/` 下的 libFuzzer 目标，默认同时开启 ASan + UBSan。
- **嵌入式端（ESP-IDF 5.x / 6.x）**：
  - 顶层 `CMakeLists.txt` 检测 `ESP_PLATFORM` 后直接调用 `idf_component_register`，**仅编译 `libs/ikb/src/*.c`（及 Kconfig `INKBOOK_WITH_READER` 打开时的 `libs/reader/src/*.c`）**，完全排除 `libs/ikb/port/`、`third_party/`、`tools/`、`apps/` 与 `tests/`。
  - FatFS 的 `ikb_io_t` 适配器与原子发布流程（§6.3）由宿主固件实现。
- **编译告警基线**：`libs/*/src` 强制启用 `-std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion`（对显式安全转换适当放宽）。

---

## 3. 全局二进制约定与零依赖编解码

### 3.1 基础数据约定

| 项目 | 约定 |
|---|---|
| 字节序 | 全格式**小端（Little-Endian）**；C 代码必须通过显式移位读写，禁止依赖未对齐强转或主机字节序 |
| 文本编码 | **UTF-8（无 BOM）**；必须是合法的 Unicode 标量序列（禁止代理区码点、超长编码与截断序列） |
| 控制字符 | 正文中允许的 C0 控制字符仅有 `0x0A`（段落边界）；`0x09` 仅允许出现在 `CODE_BLOCK` Span 覆盖范围内；禁止 `0x00`、`0x0D` 及其它 C0/C1 控制字符；`TEXT_VERBATIM` 下非法控制字符按 §4.5 规则 7 **等长替换**而非删除 |
| 特殊码点 | `U+2028` = 段内软换行；`U+FFFC` = 插图占位符；`U+00AD` = 西文软连字符。完整正文模型见 §4.5 |
| 对齐与填充 | 所有结构表、段偏移及图像 Blob 按 **4 字节对齐**（`IKB1` 头内所有 `u64` 按 **8 字节对齐**）；**所有对齐填充字节必须为 `0x00`** |
| 确定性 | 在**相同输入、相同工具版本、相同参数**下，写端必须产出逐字节一致的文件（时间戳规则见 §5.3） |
| 校验算法 | **IEEE 802.3 CRC-32**（多项式 `0xEDB88320`，初始值 `0xFFFFFFFF`，结果按位取反），采用 16 项 nibble 表实现（64 B 静态常量表，零 zlib 依赖），并附带纯 C 的 `ikb_crc32_combine()` 支持两段 CRC 合并 |

### 3.2 `PackBits` 字节 RLE 编解码（`IKB_CODEC_PACKBITS = 1`）

经典无状态字节级游程编码，解码器约 20 行 C11，**解码工作内存 0 字节**，支持无 PSRAM 的小 RAM MCU 逐行流式解码：

- 循环读取 1 字节有符号控制字 `c`（`int8_t`）：
  - `0 <= c <= 127`：字面串（Literal Run），紧跟 `c + 1` 个原始字节，原样复制到输出。
  - `-127 <= c <= -1`：重复串（Repeat Run），紧跟 `1` 个字节 `v`，连续输出 `1 - c`（即 `2..128`）个 `v`。
  - `c == -128`（`0x80`）：NO-OP，跳过。
- **按行独立编码（必须）**：像素数据的每一行（`stride` 字节）必须独立编码，任何字面串或重复串都不得跨越行边界。这样逐行流式解码和按行定位只需常数状态。
- 安全规则：输入提前耗尽或输出即将超过 `raw_size` 时，立即返回 `IKB_ERR_FORMAT`。

### 3.3 `LZ4_RAW` 块编解码（`IKB_CODEC_LZ4_RAW = 2`）

采用标准 **LZ4 Raw Block 格式**（不含 LZ4 Frame 头/尾校验，因为外层已自带精确 `data_size`、`raw_size` 与 `CRC-32`）：

- 压缩流由若干顺序排列的 **Sequence** 组成：
  ```text
  [Token: 1B] [LitLenExt: 0..k B] [Literals: lit_len B] [Offset: 2B LE] [MatchLenExt: 0..m B]
  ```
- **解码规则**：
  1. 读 `token`：
     - `lit_len = token >> 4`。若 `lit_len == 15`，循环读取下一字节 `b` 并 `lit_len += b`，直至 `b < 255`。**每次累加前都必须先检查累加后不超过输出剩余空间**，防止 32 位平台 `size_t` 溢出回绕。
     - 校验输入剩余 ≥ `lit_len` 且输出剩余 ≥ `lit_len`，复制 `lit_len` 个字面字节到输出 `op`。
     - **若此时输入已精确读完，解码正常结束**（最后一个 Sequence 必须以 Literals 结尾，无 Offset/Match）。
  2. 读 2 字节小端 `offset`（必须满足 `1 <= offset <= (op - dst_start)`，禁止 `offset == 0` 或越界回溯）。
  3. `match_len = (token & 0x0F) + 4`。若 `(token & 0x0F) == 15`，循环读取下一字节 `b` 并 `match_len += b`，直至 `b < 255`（同样逐次做溢出检查）。
  4. 校验输出剩余 ≥ `match_len`，从 `op - offset` **按字节顺序逐字节复制到 `op`**（当 `offset < match_len` 时，重叠复制自然展开为周期重复，不得用 `memcpy` 破坏重叠语义）。
  5. 结束时必须满足 `op == dst_start + raw_size`，否则返回 `IKB_ERR_FORMAT`。
- **压缩器（纯 C11 写端）**：标准 LZ4 fast 算法，4096 项哈希表（16 KiB 临时表）匹配 4 字节前缀，约 100 行 C11。写端必须满足：
  - **遵守官方块尾规则**：最后 5 字节必须为字面量，最后一个匹配的起点距块尾不少于 12 字节，以保证产出可被参考实现 `LZ4_decompress_safe` 解码；
  - **退回 RAW**：若 `raw_size < 13` 或压缩后体积 `>= raw_size`，必须改用 `IKB_CODEC_RAW`，绝不产生体积膨胀；`raw_size == 0` 时 `codec` 必须为 `RAW`。
- **MCU 性能特征（估算，待 M4 实测）**：解码工作内存 **0 字节**（直接回溯输出缓冲，但需要完整输出缓冲）；ESP32-S31 上解压 15 KiB 正文约亚毫秒级，解压 120 KiB `I4` 图像约数毫秒（受 PSRAM 带宽限制）。注意：SD 卡读取同等数据量通常在 10 ms 量级，**开章耗时的主体是 I/O 而非解压**。

### 3.4 E-Ink 灰度图像编码方案

将 **像素格式（`pixel_fmt`）** 与 **压缩算法（`codec`）** 正交解耦。所有原生像素格式遵循统一约定：
- **正亮度极性**：`0 = 纯黑`，最大值 = `纯白`；
- **感知灰度空间**：像素值为感知亮度（对 sRGB 做 BT.601 加权得到的值，带 gamma 编码），不是线性光强；面板相关的 gamma 与波形 LUT 由宿主驱动负责；
- **行主序、MSB-first 紧凑打包**：每行字节数 `stride = (enc_w * bpp + 7) / 8`，行尾多余 bit 必须清 `0`。

| `pixel_fmt` | 名称 | 位深 | `stride` | 行内打包与转 `L8` 规则 | 适用场景 |
|---:|---|---:|---|---|---|
| `0` | `IKB_PIX_NONE` | — | `0` | 无像素数据，仅占位 | 缺图 / 无图精简版 |
| `1` | `IKB_PIX_I1` | 1 bpp | `(w + 7) / 8` | `bit7` 最左；`v ? 0xFF : 0x00` | 黑白线稿、扫描文字、已抖动二值图、DU/A2 快刷 |
| `2` | `IKB_PIX_I2` | 2 bpp | `(w + 3) / 4` | `bits[7:6]` 最左；`v * 85` | 4 阶灰度、高压缩简图 |
| `3` | `IKB_PIX_I4` | **4 bpp** | `(w + 1) / 2` | **高 4 位 = 偶数列 `x`，低 4 位 = 奇数列 `x+1`；`(v << 4) \| v`（即 `v * 17`）** | **默认首选**：对应主流 E-Ink 面板 GC16 16 阶灰阶，体积较 `L8` 减半 |
| `4` | `IKB_PIX_L8` | 8 bpp | `w` | 1 字节/像素（`0x00..0xFF`） | 需由固件自行执行面板定制抖动 |
| `16` | `IKB_PIX_JPEG` | — | `0` | 原始 JPEG 字节直通（`codec` 必须为 `RAW`）；需宿主注入解码器（§8.4） | MCU 在线包直通 / 彩图归档 |
| `17` | `IKB_PIX_PNG` | — | `0` | 原始 PNG 字节直通（`codec` 必须为 `RAW`）；需宿主注入解码器（§8.4） | MCU 直通 / 无损原图 |

**编码策略建议**：
- **PC 端 `epub2ikb`（常规插图/照片）**：下采样至 `--image-width`（默认最大宽 `640 px`）→ 转 BT.601 亮度 `L8` → **默认不抖动**，按最近灰阶量化至 `I4`（16 阶在墨水屏上色带不明显）→ 比较 `LZ4_RAW` / `PACKBITS` / `RAW` 取最小者写入。
  - 只有当用户显式把 `--image-width` 设为目标设备的正文宽度（如 684 px 视口减去左右边距后的 `612 px`），并选择 `--dither bayer|fs` 时，才执行 4×4 Bayer 或 Floyd-Steinberg 抖动并置 `DITHERED` 标志。
  - 写端应当只在“编码尺寸即预期绘制尺寸”时设置 `DITHERED`；读端对需要缩放的 `DITHERED` 图的处理见 §8.4。
- **PC 端 `epub2ikb`（图表/公式/行内小图）**：`I4` 或 `I1` + `min(LZ4_RAW, PACKBITS, RAW)`，保持笔画锐利，无 JPEG 蚊式噪点。
- **MCU 端离线展开在线源**：直接 `JPEG`/`PNG`（`RAW`）直通落盘，同时从 JPEG SOF 段或 PNG IHDR 段探测尺寸，写入 `enc_w`/`enc_h`/`orig_w`/`orig_h`，并写入独立的 `data_offset`/`data_crc32`。开章仍然零读图，**首次显示含图页时经宿主注入的解码器（§8.4）解码**。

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
| Image Blob #0  (data_size B + pad4)  -> 对应 Images[i].data_crc32     |
| Image Blob #1  (data_size B + pad4)                                   |
| ...                                                                   |
+-----------------------------------------------------------------------+ total_size (4B aligned)
```

**规范布局（必须）**：记 `align4(x) = (x + 3) & ~3`，则：

| 量 | 规范取值 |
|---|---|
| `tables_end` | `0x40 + span_count*12 + footnote_count*12 + image_count*40` |
| `str_pool_offset` | `str_pool_size > 0` 时等于 `tables_end`，否则为 `0` |
| `pool_end` | `str_pool_size > 0` 时为 `align4(str_pool_offset + str_pool_size)`，否则为 `tables_end` |
| `text_offset` | `pool_end` |
| `meta_text_size` | `align4(text_offset + text_disk_size)` |
| Blob 排列 | 按 `Images[]` 下标顺序紧密排列：第一个有数据的 Blob 起于 `meta_text_size`，后续每个 Blob 起于 `align4(前一 Blob 的 data_offset + data_size)`；`data_size == 0` 的条目不占空间 |
| `total_size` | `align4(最后一个 Blob 末尾)`；无 Blob 时等于 `meta_text_size` |

写端必须产出上述规范布局，且所有末尾填充字节必须为 `0x00`。读端必须校验所有区段落在 `[0, total_size)` 内、互不重叠、偏移满足对齐要求；读端**可以**拒绝非规范布局（返回 `IKB_ERR_FORMAT`）。

### 4.2 `IKC1` Header（固定 64 字节）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `char[4]` | `magic` | `"IKC1"`（`0x49 0x4B 0x43 0x31`） |
| `0x04` | 2 | `u16` | `version` | 主版本 `1`；读端遇到不支持的版本必须返回 `IKB_ERR_UNSUPPORTED`（§6.2） |
| `0x06` | 2 | `u16` | `flags` | **compat 位（未知位忽略）**：bit0 `HAS_IMAGES`；bit1 `HAS_FOOTNOTES`；bit2 `HAS_SPANS`；bit3 `PAGE_IMAGES`（整章为整页图/漫画，仅作提示，见 §8.3）；bit4 `TEXT_VERBATIM`（§4.5）；bit5 `HAS_MISSING_IMAGES`（存在因源数据缺失而无像素的插图，宿主可在源数据到位后重新生成本章）；bit6..7 保留。**incompat 位**：bit8..15 保留，读端遇到不认识的置位必须返回 `IKB_ERR_UNSUPPORTED` |
| `0x08` | 4 | `u32` | `chapter_uid` | 稳定章节 UID（外部来源章节 ID 或本地顺序编号 `0..N-1`）；在同一本书内必须唯一 |
| `0x0C` | 4 | `u32` | `total_size` | 整个 `IKC1` 块总字节数（4 字节对齐） |
| `0x10` | 4 | `u32` | `meta_text_size` | 前半段 `[0 .. meta_text_size)` 字节长（4 字节对齐，`<= total_size`；无 Blob 时等于 `total_size`） |
| `0x14` | 4 | `u32` | `text_offset` | `Text` 段相对偏移（规范取值见 §4.1） |
| `0x18` | 4 | `u32` | `text_raw_size` | 解压后 UTF-8 正文字节数；当 `image_count > 0` 时必须 `>= image_count * 3`（每张图在 `Text` 中占 1 个 3 字节 `U+FFFC`）；仅当 `image_count == 0` 时允许为 `0` |
| `0x1C` | 4 | `u32` | `text_disk_size` | 磁盘存储的 `Text` 字节数（`RAW` 时等于 `text_raw_size`） |
| `0x20` | 1 | `u8` | `text_codec` | 只允许 `0 = IKB_CODEC_RAW`（设备端 `.ikc` 默认）或 `2 = IKB_CODEC_LZ4_RAW`（PC 端默认）；正文禁止使用 `PACKBITS` |
| `0x21` | 1 | `u8` | `reserved0` | 写 `0` |
| `0x22` | 2 | `u16` | `footnote_count` | `Footnotes[]` 条数 |
| `0x24` | 2 | `u16` | `image_count` | `Images[]` 条数 |
| `0x26` | 2 | `u16` | `reserved1` | 写 `0` |
| `0x28` | 4 | `u32` | `span_count` | `Spans[]` 条数（`u32`，避免密集样式章节溢出） |
| `0x2C` | 4 | `u32` | `str_pool_offset` | `StringPool` 相对偏移（规范取值见 §4.1） |
| `0x30` | 4 | `u32` | `str_pool_size` | `StringPool` 有效字节数（不含末尾对齐填充） |
| `0x34` | 4 | `u32` | `char_count_utf16` | 正文 UTF-16 码元总数（含插图占位符；可选，未计算写 `0`；用法见 §4.5） |
| `0x38` | 4 | `u32` | `header_crc32` | `Header[0x00 .. 0x38)` 共 56 字节的 IEEE CRC-32 |
| `0x3C` | 4 | `u32` | `meta_text_crc32` | `[0x40 .. meta_text_size)` 全段（含表、串池、磁盘上的正文及末尾 0 填充）的 IEEE CRC-32；当 `meta_text_size == 0x40` 时为 `0x00000000` |

**`flags` 一致性（必须）**：写端必须保证 `HAS_IMAGES == (image_count > 0)`、`HAS_FOOTNOTES == (footnote_count > 0)`、`HAS_SPANS == (span_count > 0)`、`HAS_MISSING_IMAGES == (存在置 SOURCE_MISSING 的 Images 条目)`；读端校验不一致时必须返回 `IKB_ERR_FORMAT`。

> 注：`text_codec` 直接复用 §3 的 `ikb_codec_t` 枚举值（`0 = RAW`, `2 = LZ4_RAW`），避免两套编码编号混淆。保留字段的读端语义见 §6.2。

### 4.3 三张定长结构表（紧接 `0x40` 排列，天然 4 字节对齐）

表起始偏移隐式确定：
- `spans_off = 0x40`
- `footnotes_off = 0x40 + span_count * 12`
- `images_off = footnotes_off + footnote_count * 12`

所有表中的 `text_offset` / `length` 均为**解压后 `Text`** 的 UTF-8 字节偏移，必须落在码点边界上，且区间不得超出 `[0, text_raw_size]`。

#### (1) `Spans[]`（12 字节/条）

**排序（必须）**：按 `(text_offset ASC, length DESC, kind ASC, arg ASC)` 排序；禁止出现四元组完全相同的重复条目。

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `text_offset` | 起始 UTF-8 字节偏移 |
| `0x04` | 4 | `u32` | `length` | UTF-8 字节长度（零长度锚点写 `0`） |
| `0x08` | 1 | `u8` | `kind` | 见下表 |
| `0x09` | 1 | `u8` | `arg` | 类型参数（标题级别/对齐/引用深度等，无用写 `0`） |
| `0x0A` | 2 | `u16` | `flags` | 保留，写 `0` |

`kind` 分区：`1..15` 为**块级**，`16..127` 为**行内**，`128..255` 为**私有扩展**。读端遇到未知或预留的 `kind` 必须忽略该条目：块级区间按普通段落处理，行内区间按无样式处理。

| `kind` | 名称 | 类别 | `length` | `arg` 含义 |
|---:|---|---|---|---|
| `1` | `IKB_SPAN_HEADING` | 块级 | `> 0` | 标题层级 `1..6` |
| `2` | `IKB_SPAN_QUOTE` | 块级 | `> 0` | 引用嵌套深度 `1..n` |
| `3` | `IKB_SPAN_CODE_BLOCK` | 块级 | `> 0` | 代码块（保留缩进与空白、禁用两端对齐） |
| `4` | `IKB_SPAN_ALIGN` | 块级 | `> 0` | `0=默认, 1=左对齐, 2=居中, 3=右对齐` |
| `5` | `IKB_SPAN_HR` | 块级 | `0` | 水平分隔线 |
| `6` | `IKB_SPAN_LIST_ITEM` | 块级 | — | **预留 v2**，v1 写端禁止产出 |
| `7` | `IKB_SPAN_TABLE` | 块级 | — | **预留 v2**，v1 写端禁止产出 |
| `16` | `IKB_SPAN_BOLD` | 行内 | `> 0` | 加粗 |
| `17` | `IKB_SPAN_ITALIC` | 行内 | `> 0` | 斜体 / 强调 |
| `18` | `IKB_SPAN_UNDERLINE` | 行内 | `> 0` | 下划线 |
| `19` | `IKB_SPAN_STRIKE` | 行内 | `> 0` | 删除线 |
| `20` | `IKB_SPAN_INLINE_CODE` | 行内 | `> 0` | 行内代码 |
| `21` | `IKB_SPAN_SUP` | 行内 | `> 0` | 上标 |
| `22` | `IKB_SPAN_SUB` | 行内 | `> 0` | 下标 |
| `23` | `IKB_SPAN_LINK` | 行内 | — | **预留 v2**（内部链接/交叉引用） |
| `24` | `IKB_SPAN_EMPHASIS_DOTS` | 行内 | — | **预留 v2**（着重号） |
| `25` | `IKB_SPAN_RUBY` | 行内 | — | **预留 v2**（注音） |

**Span 语义规则（必须）**：
1. **块级 Span（`1..4`）**必须对齐段落边界：起点为 `0` 或满足 `Text[o-1] == '\n'`；终点 `e = o + length` 满足 `e == text_raw_size` 或 `Text[e] == '\n'`。可以覆盖多个连续段落；`length` 不包含末尾的 `\n`。
2. `HEADING` 与 `CODE_BLOCK` 彼此之间、各自之间都不得重叠，且**不得覆盖块级插图段落**（行内小图可出现在 `HEADING` 内）。
3. `QUOTE` 可以嵌套：内层必须被外层完全包含，且内层 `arg` = 外层 `arg + 1`；最外层 `arg = 1`。`HEADING`、`CODE_BLOCK` 和块级插图段落可以位于 `QUOTE` 内。
4. `ALIGN` 可以与任何块级 Span 叠加；同一段落上有多个 `ALIGN` 时，以最内层（`length` 最小者）为准。
5. **`HR`** 的 `length = 0`，`text_offset` 必须指向一个**空段落**的段首：即 `(o == 0 && (text_raw_size == 0 || Text[0] == '\n'))` 或 `(o > 0 && Text[o-1] == '\n' && o < text_raw_size && Text[o] == '\n')`。该空段落渲染为分隔线，而非空行。转换器应当忽略章节末尾的装饰性 `<hr/>`（配合 §4.5 规则 1）。
6. **行内 Span（`16..`）**不得包含 `\n`（可以包含 `U+2028`）；彼此可以任意重叠，样式按位或叠加。

#### (2) `Footnotes[]`（12 字节/条，按 `text_offset ASC` 排序）

脚注以零宽旁路锚点存放，不在 `Text` 中插入任何字符：

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `text_offset` | 正文 UTF-8 字节锚点；注标渲染在 `Text[text_offset]` 之前（紧随前一个字符） |
| `0x04` | 4 | `u32` | `str_offset` | 注释文本在 `StringPool` 中的相对偏移 |
| `0x08` | 2 | `u16` | `str_len` | 注释文本字节长度（不含 NUL） |
| `0x0A` | 2 | `u16` | `flags` | 保留，写 `0` |

- 同一 `text_offset` 上有多条脚注时，按表中顺序依次渲染（写端按源文顺序写入，排序必须稳定）。
- 注释文本必须是合法 UTF-8 纯文本，可以包含 `U+2028`，不得包含 `\n`。

#### (3) `Images[]`（40 字节/条，`text_offset` 严格递增）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `text_offset` | 指向该图在 `Text` 中对应的 `U+FFFC` 占位符 |
| `0x04` | 2 | `u16` | `orig_w` | 降采样前的原图宽度（仅作信息；未知时写入与 `enc_w` 相同的值） |
| `0x06` | 2 | `u16` | `orig_h` | 降采样前的原图高度（同上） |
| `0x08` | 2 | `u16` | `enc_w` | 编码存储像素宽；**`pixel_fmt != NONE`（含 JPEG/PNG）时必须非 0**；`NONE` 写 `0` |
| `0x0A` | 2 | `u16` | `enc_h` | 编码存储像素高；规则同上 |
| `0x0C` | 2 | `u16` | `stride` | 原始像素行字节数（`JPEG`/`PNG`/`NONE` 写 `0`） |
| `0x0E` | 1 | `u8` | `pixel_fmt` | 见 §3.4 |
| `0x0F` | 1 | `u8` | `codec` | 见 §3.2–§3.3；`JPEG`/`PNG` 必须为 `RAW` |
| `0x10` | 2 | `u16` | `flags` | bit0 `IS_INLINE`（行内小图）；bit1 `DITHERED`（已按绘制尺寸抖动）；bit2 `FULL_PAGE`（满屏铺满，整页图的唯一决定字段）；bit3 `TRANSPARENT_WHITE`（透明底已合白）；bit4 `SOURCE_MISSING`（写出时源图不可得，仅允许与 `pixel_fmt == NONE` 同时出现）；bit5..15 保留写 `0` |
| `0x12` | 2 | `u16` | `alt_len` | `alt` 在 `StringPool` 中长度（`0` 为无） |
| `0x14` | 4 | `u32` | `alt_offset` | `alt` 在 `StringPool` 中相对偏移（`alt_len == 0` 时写 `0`） |
| `0x18` | 4 | `u32` | `data_offset` | Blob 相对 `IKC1` 起点偏移（4B 对齐，`>= meta_text_size`，规范取值见 §4.1）；无数据写 `0` |
| `0x1C` | 4 | `u32` | `data_size` | Blob 磁盘有效字节数（不含末尾对齐填充） |
| `0x20` | 4 | `u32` | `raw_size` | 解压后字节数（原生像素必须等于 `stride * enc_h`；`JPEG`/`PNG` 等于 `data_size`） |
| `0x24` | 4 | `u32` | `data_crc32` | `[data_offset .. data_offset + data_size)` 的 IEEE CRC-32；无数据写 `0` |

**插图规则（必须）**：
1. 每个 `Images[]` 条目在 `Text` 中对应**恰好一个** `U+FFFC`（字节 `EF BF BC`），`text_offset` 指向其首字节。因此 `text_offset` 严格递增。
2. **块级图**（`IS_INLINE = 0`）的 `U+FFFC`：未置 `TEXT_VERBATIM` 时必须单独成段（前为段首、后为段尾）；置 `TEXT_VERBATIM` 时可以出现在段落中间（避免为独段而插入改变偏移的 `\n`），读端在其前后强制拆分版面（见 §8.3 (2) 第 8 条）。**行内图**（`IS_INLINE = 1`）的 `U+FFFC` 与文字同处一段，同一段内可包含多张行内图。
3. `pixel_fmt == NONE` 时 `enc_w = enc_h = stride = data_offset = data_size = raw_size = data_crc32 = 0`；若 `orig_w/orig_h` 非 0，读端可以用它绘制占位框。区分两种 `NONE`：有意的无图（如无图精简版）不置 `SOURCE_MISSING`；写出时源图暂不可得的置 `SOURCE_MISSING`，并在 Header 置 `HAS_MISSING_IMAGES`，提示宿主在源图可得后重新生成本章（`.ikc` 自包含，重新生成后原子替换即可）。
4. 排版只使用 `enc_w/enc_h` 计算尺寸与宽高比，因此开章阶段永远不需要读取 Blob。

### 4.4 单章体量上限三层策略

- **格式规范**：不设硬上限（`u32` 容纳）。
- **读端 `libikb`**：由调用方通过 `ikb_limits_t` 配置（桌面默认 `16 MiB` 或不限；ESP32 固件按 PSRAM 预算传入 `512 KiB` 或 `1 MiB`），同时限制 `span_count` 等表项数量，防范畸形文件 OOM。
- **写端转换器（`txt2ikb`/`epub2ikb`）**：提供 `--max-chapter-bytes`，**默认 `512 KiB`**（约 17 万汉字），传 `0` 关闭自动拆章。两者都优先在段落边界拆分。TXT 单个正文段落超限时按 UTF-8 标量边界拆分，若上限小于一个字符或完整标题则报错。EPUB 保留完整富文本段落，单段可能超过该值。

### 4.5 正文文本模型（`Text`）

1. **段落**：`Text` 是由单个 `\n`（`0x0A`）分隔的段落序列。`Text` **不得以 `\n` 结尾**（最后一段之后不写换行，章末不留空段落）。
2. **空段落**：连续的 `\n\n` 之间是一个空段落。未置 `TEXT_VERBATIM` 时渲染为一个 `line_height` 高的空白（被 `HR` 标记的空段落除外）；写端从 TXT 转换时，用空行分隔的普通段落必须折叠为单个 `\n`，只保留有意义的空行（如场景分隔）。**置 `TEXT_VERBATIM` 时空段落为零高度**，仅作偏移占位（源文本常以 `\n\n` 分段，保留原样才能保证偏移等长；见规则 7）。
3. **软换行**：`U+2028 LINE SEPARATOR` 表示段内软换行（`<br/>`）。它在 UTF-16 中与 `\n` 等长（1 个码元）。
4. **插图占位符**：`U+FFFC` 仅用作插图占位符（§4.3 (3)）。写端必须清除源文本中原有的 `U+FFFC`；读端遇到没有对应 `Images[]` 条目的 `U+FFFC` 时渲染为空。
5. **制表符**：`U+0009` 只能出现在 `CODE_BLOCK` 内，读端将其展开到下一个制表位（制表位宽 = 4 × 空格宽度）。
6. **规范化**：未置 `TEXT_VERBATIM` 时，写端应当做规范化：剥离无显示意义的零宽格式字符（如 `U+200B`、`U+FEFF`），**必须保留 `U+00AD`（软连字符）、`U+2028`（软换行）和 `U+200D`（ZWJ）**，统一非常规空白并校验标量合法性。
7. **`TEXT_VERBATIM`（IKC1 `flags` bit4）**：置位时，`Text` 必须由**源文本流**（由集成方定义，例如在线源解析器输出的纯文本流）逐字符得到，不做折叠或剥离，只允许以下映射，且除第一项外全部**保持 UTF-16 长度不变**：
   - 在插图位置插入 `U+FFFC`（每张图 1 个码元，由规则 8 的公式扣除）；
   - 把源文本中表示软换行的单个换行符映射为 `U+2028`；
   - §3.1 控制字符清洗采用等长替换：`\r\n` 中的 `\r` → `U+200B`，独立 `\r` → `\n`，代码块外 `\t` → `U+0020`，其余非法 C0/C1 → `U+200B`。

   段落分隔保留源文本原样（包括 `\n\n`，此时空段落按规则 2 零高度渲染）；块级图不要求独段（见 §4.3 (3) 规则 2）。从需要与外部云端同步 UTF-16 字符进度的在线源转换时，写端应当置位此标志。
8. **偏移换算**：格式内所有偏移都是解压后 `Text` 的 UTF-8 字节偏移。`char_count_utf16` 统计全部 UTF-16 码元，包括占位符。在 `TEXT_VERBATIM` 下，本地位置 `p` 与外部不含插图占位符的 UTF-16 进度的参考换算为：

   $$\text{ext\_utf16}(p) = \text{utf16}(p) - \left|\{\, i : \text{Images}[i].\text{text\_offset} < p \,\}\right|$$

   由于规则 7 保证除 `U+FFFC` 外全部映射等长，该公式对源文本流精确成立。外部服务自身的计数口径是否与源文本流一致，由集成方核对（如 [integration-weread.md](integration-weread.md) §4）。
9. **默认可忽略码点**：读端必须把 `U+200B..U+200F`、`U+2060..U+2064`、`U+FEFF`、`U+FE00..U+FE0F`（变体选择符）以及未在断点处断开的 `U+00AD` 按零宽处理（不测宽、不绘制、不显示缺字方框）；`U+200D` 在 v1 中同样零宽且不做 ZWJ 组合。`TEXT_VERBATIM` 文本会保留这些码点，读端不得依赖写端剥离它们。**仅含默认可忽略码点的段落（例如 `\r\n\r\n` 等长替换后产生的 `U+200B` 段）在排版上视同空段落**；段首已有缩进检测与段末孤字计数同样跳过默认可忽略码点。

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
+-----------------------------------------------------------------------+ 第一个非缺章的 offset (4B aligned)
| Embedded IKC1 #0 (与独立 .ikc 逐字节等价, 4B 对齐)                     |
| Embedded IKC1 #1 (与独立 .ikc 逐字节等价, 4B 对齐)                     |
| ...                                                                   |
+-----------------------------------------------------------------------+ file_size
```

> 注：各区段只要求 4 字节对齐，因此 Metadata、Chapter Index 等区段内部的 `u64` 字段**不保证** 8 字节对齐。读端必须按字节显式解码（§3.1），禁止指针强转。所有非空区段之间不得重叠；**非缺章**嵌入章节按 Chapter Index 顺序排列，偏移严格递增且互不重叠。

### 5.2 `IKB1` Header（固定 96 字节，全字段自然对齐）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `char[4]` | `magic` | `"IKB1"`（`0x49 0x4B 0x42 0x31`） |
| `0x04` | 2 | `u16` | `version` | 主版本 `1`（§6.2） |
| `0x06` | 2 | `u16` | `flags` | **compat 位**：bit0 `HAS_COVER`；bit1 `HAS_TOC`；bit2 `PAGE_IMAGES`（整书为整页图，仅作提示）；bit3 `VERTICAL_RTL`（v1 读端按横排降级）；bit4 `HAS_MISSING_CHAPTERS`（§5.6）；bit5..7 保留。**incompat 位**：bit8..15 保留 |
| `0x08` | 4 | `u32` | `chapter_count` | 章节数（`>= 1`，含缺章占位） |
| `0x0C` | 4 | `u32` | `toc_count` | 目录条目数（无目录写 `0`） |
| `0x10` | 8 | `u64` | `file_size` | 完整 `.ikb` 预期总字节数（打开时校验防截断） |
| `0x18` | 8 | `u64` | `meta_offset` | Metadata 区绝对偏移（`meta_size == 0` 时写 `0`） |
| `0x20` | 4 | `u32` | `meta_size` | Metadata 区有效字节长（不含末尾对齐填充） |
| `0x24` | 4 | `u32` | `meta_crc32` | `[meta_offset, meta_offset + meta_size)` 的 CRC-32（`meta_size == 0` 时写 `0`） |
| `0x28` | 8 | `u64` | `cover_offset` | Cover 区绝对偏移（无封面写 `0`） |
| `0x30` | 4 | `u32` | `cover_size` | Cover 区有效字节长（`16 + 载荷长度`，不含末尾对齐填充；无封面写 `0`） |
| `0x34` | 4 | `u32` | `cover_crc32` | `[cover_offset, cover_offset + cover_size)` 的 CRC-32（无封面写 `0`） |
| `0x38` | 8 | `u64` | `toc_offset` | TOC 区绝对偏移（`toc_count == 0` 写 `0`） |
| `0x40` | 4 | `u32` | `toc_size` | TOC 区有效字节长（条目 + TOC 串池，不含末尾对齐填充；无目录写 `0`） |
| `0x44` | 4 | `u32` | `toc_crc32` | `[toc_offset, toc_offset + toc_size)` 的 CRC-32（无目录写 `0`） |
| `0x48` | 8 | `u64` | `index_offset` | Chapter Index 区绝对偏移 |
| `0x50` | 4 | `u32` | `index_size` | 必须等于 `chapter_count * 32` |
| `0x54` | 4 | `u32` | `index_crc32` | Chapter Index 区 CRC-32 |
| `0x58` | 4 | `u32` | `reserved` | 写 `0` |
| `0x5C` | 4 | `u32` | `header_crc32` | `Header[0x00 .. 0x5C)` 共 92 字节的 IEEE CRC-32 |

**`flags` 与空区段一致性（必须）**：
- `HAS_COVER` 必须等于 `(cover_offset != 0)`，且 `cover_offset != 0` 时 `cover_size > 16`（与 §5.4 一致）；`cover_offset == 0` 时 `cover_size = cover_crc32 = 0`。
- `HAS_TOC` 必须等于 `(toc_count > 0)`，且 `toc_count > 0` 时 `toc_offset >= 96 && toc_size >= toc_count * 16`；`toc_count == 0` 时 `toc_offset = toc_size = toc_crc32 = 0`。
- `HAS_MISSING_CHAPTERS` 必须等于「Chapter Index 中存在至少一个缺章占位条目」。
- 读端校验上述条件不一致时，必须返回 `IKB_ERR_FORMAT`。

### 5.3 Metadata 区（零 JSON 依赖的二进制 TLV）

顺序排列 `(u16 tag, u16 len, u8 val[len])`，直到恰好耗尽 `meta_size`；TLV 之间不填充，未知 `tag` 直接跳过。所有文本值必须是合法 UTF-8。

| `tag` | 名称 | 值格式 | 重复 |
|---:|---|---|---|
| `0x0001` | `IKB_META_TITLE` | UTF-8 书名 | 单值 |
| `0x0002` | `IKB_META_AUTHOR` | UTF-8 作者 | **可重复**（多作者，按出现顺序） |
| `0x0003` | `IKB_META_LANG` | BCP-47 语言码（如 `zh-CN`、`en`） | 单值 |
| `0x0004` | `IKB_META_BOOK_ID` | 稳定书籍 ID（如 UUID 或外部书库 ID） | 单值 |
| `0x0005` | `IKB_META_PUBLISHER` | 出版社 | 单值 |
| `0x0006` | `IKB_META_ISBN` | ISBN 字符串 | 单值 |
| `0x0007` | `IKB_META_SERIES` | 丛书 / 系列名 | 单值 |
| `0x0008` | `IKB_META_DESCRIPTION` | 书籍简介 | 单值 |
| `0x0009` | `IKB_META_SOURCE_VER` | 来源版本号（UTF-8 字符串） | 单值 |
| `0x000A` | `IKB_META_CREATED_AT` | 生成时间（固定 8 字节 `u64` 小端 Unix 秒） | 单值 |
| `0x000B` | `IKB_META_GENERATOR` | 生成工具名与版本（如 `epub2ikb/1.0`） | 单值 |
| `0x8000+` | 私有扩展区 | 供上游业务自定义，标准阅读器忽略 | — |

- 单值 tag 重复出现时，读端以第一个为准。
- **时间戳与确定性**：写端默认**不写** `CREATED_AT`。只有设置了环境变量 `SOURCE_DATE_EPOCH`（优先），或显式传入 `--timestamp` 时才写入。

### 5.4 Cover 封面区（16 B 头 + 载荷）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 2 | `u16` | `orig_w` | 原图宽 |
| `0x02` | 2 | `u16` | `orig_h` | 原图高 |
| `0x04` | 2 | `u16` | `enc_w` | 编码后宽（必须非 0） |
| `0x06` | 2 | `u16` | `enc_h` | 编码后高（必须非 0） |
| `0x08` | 2 | `u16` | `stride` | 原始像素行字节数（`JPEG`/`PNG` 写 `0`） |
| `0x0A` | 1 | `u8` | `pixel_fmt` | 同 §3.4（不得为 `NONE`） |
| `0x0B` | 1 | `u8` | `codec` | 同 §3.2–§3.3 |
| `0x0C` | 2 | `u16` | `flags` | 同 `Images[].flags`，仅 `DITHERED`、`TRANSPARENT_WHITE` 有意义 |
| `0x0E` | 2 | `u16` | `reserved` | `0` |
| `0x10` | `cover_size - 16` | `u8[]` | `data` | 图像载荷 |

**Cover 校验规则（必须）**：
- `cover_size > 16`；`enc_w > 0 && enc_h > 0`；`pixel_fmt != IKB_PIX_NONE`。
- 当 `pixel_fmt ∈ {I1, I2, I4, L8}`：`stride` 必须等于 `(enc_w * bpp + 7) / 8`，`raw_size = (uint64_t)stride * enc_h` 不得溢出且须 `<= limits->max_image_raw_bytes`；当 `codec == RAW` 时必须满足 `cover_size - 16 == raw_size`。
- 当 `pixel_fmt ∈ {JPEG, PNG}`：`stride` 必须为 `0`，`codec` 必须为 `RAW`。

### 5.5 TOC 多级目录区（16 B/条 + TOC StringPool）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 4 | `u32` | `chapter_index` | 0-based 章节下标（`< chapter_count`；可以指向缺章，UI 置灰） |
| `0x04` | 4 | `u32` | `text_offset` | 目标章内 UTF-8 锚点偏移（章首为 `0`；指向非缺章时须落于码点边界且 `<= text_raw_size`；**指向缺章时必须为 `0`**） |
| `0x08` | 4 | `u32` | `title_offset` | 相对 TOC StringPool（起于 `toc_offset + toc_count * 16`）的字节偏移 |
| `0x0C` | 2 | `u16` | `title_len` | 标题 UTF-8 字节长 |
| `0x0E` | 1 | `u8` | `level` | 目录层级（`0` = 顶层卷/章，`1` = 二级节，以此类推） |
| `0x0F` | 1 | `u8` | `flags` | 保留，写 `0` |

- TOC 条目必须按阅读顺序排列。
- 写端**应当**规范化 `level`（首条为 `0`，相邻条目每次最多加深 1）；读端**不应**仅因层级跳级拒绝整书。

### 5.6 Chapter Index（固定 32 B/条）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| `0x00` | 8 | `u64` | `offset` | 嵌入 `IKC1` 的绝对文件偏移（4 字节对齐）；缺章写 `0` |
| `0x08` | 4 | `u32` | `size` | 嵌入 `IKC1` 字节总长（必须等于 `IKC1.total_size`）；缺章写 `0` |
| `0x0C` | 4 | `u32` | `chapter_uid` | 镜像 `IKC1.chapter_uid`；写端必须保证书内唯一（读端不强制校验，见 §7.3） |
| `0x10` | 4 | `u32` | `text_raw_size` | 镜像 `IKC1.text_raw_size`（用于不读章即可计算全书进度）；缺章可以写入预期值或 `0` |
| `0x14` | 4 | `u32` | `char_count_utf16` | 镜像 `IKC1.char_count_utf16`；缺章可以写入预期值或 `0` |
| `0x18` | 2 | `u16` | `image_count` | 镜像 `IKC1.image_count`；缺章写 `0` |
| `0x1A` | 2 | `u16` | `flags` | 镜像 `IKC1.flags`；缺章写 `0` |
| `0x1C` | 4 | `u32` | `meta_text_crc32` | 镜像 `IKC1.meta_text_crc32`；缺章写 `0` |

- **合法性约束（必须）**：每条记录必须二选一：
  - **缺章占位**：`offset == 0 && size == 0`（且 `image_count = flags = meta_text_crc32 = 0`，Header 必须置 `HAS_MISSING_CHAPTERS`）；对缺章调用 `ikb_open_chapter` 返回 `IKB_ERR_NOT_FOUND`；
  - **已嵌入章节**：`offset >= 96 && (offset & 3) == 0 && size >= 64 && (size & 3) == 0 && offset + size <= file_size`。禁止 `(offset == 0) ^ (size == 0)` 的半缺章状态。
- **镜像一致性（必须）**：读端打开非缺章并校验 `IKC1.header_crc32` 后，必须逐项比对全部镜像字段；不一致时返回 `IKB_ERR_FORMAT`。

### 5.7 `.ikc` → `.ikb` 无损零转码流式合并流程

1. 写入 96 B 占位 Header → 顺序写入 `Metadata`、`Cover`、`TOC` 及 `chapter_count × 32 B` 占位 `Chapter Index`，记录各区偏移、长度与 CRC-32。
2. 对每个章节，按阅读顺序：
   - **已缓存章节**：读取并校验其 64 B `IKC1` Header（`header_crc32`、边界检查、实际长度等于 `total_size`、`chapter_uid` 在书内唯一）；记录它在目标 `.ikb` 中的起始 `offset`（4B 对齐）及镜像字段到 `Chapter Index[i]`；使用固定 **4 KiB 栈/静态缓冲**将整个 `.ikc` 原样流式拷贝到目标 `.ikb`，默认同时增量校验 `meta_text_crc32`（`--verify-all` 时还校验每个图片 Blob 的 `data_crc32`）；**零正文解压、零图片解码、零内部偏移改写**。
   - **缺章**：只写入占位条目（`offset = size = 0`，保留 `chapter_uid` 与可选的预期 `text_raw_size`）。
3. 回写最终 `Chapter Index`（计算 `index_crc32`）与 96 B `IKB1` Header（填入 `file_size`、`flags` 与 `header_crc32`），然后按 §6.3 原子发布。

---

## 6. 分级分段 CRC-32 校验、兼容策略与安全模型

### 6.1 分级校验与强制安全清单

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
- **先验头再分配**：所有缓冲区分配都必须在 `header_crc32`、版本与 incompat 标志、`ikb_limits_t` 校验通过之后执行。
- **64-bit 防溢出范围判断**：全部区段检查统一使用 `offset <= limit && size <= limit - offset`；乘法（如 `count * 12`、`stride * enc_h`）必须先做溢出检查。
- **规范布局与表项校验**：IKC1 各区段按 §4.1 校验；Span、脚注、插图、TOC 的偏移必须落在 `[0, text_raw_size]` 内，串池引用必须落在 `[0, str_pool_size)` 内；标志位与计数按 §4.2 / §5.2 校验。
- **镜像一致性**：按 §5.6 校验 Chapter Index 与 IKC1 头部。
- **单图损坏容错**：单张图片的 `data_crc32` 校验或像素解码失败时，只返回该图的错误并渲染 `alt` 占位，不影响本章文本与其他插图。
- **原子落盘**：所有写文件操作必须遵循 §6.3。

### 6.2 版本与兼容策略

| 机制 | 写端 | 读端 |
|---|---|---|
| `version`（主版本） | 写 `1` | 遇到大于自身支持的版本必须返回 `IKB_ERR_UNSUPPORTED` |
| `flags` compat 位（bit0..7） | 只置已定义的位 | 忽略不认识的位 |
| `flags` incompat 位（bit8..15） | v1 全部写 `0`；未来不兼容的扩展通过置 incompat 位表达 | 遇到不认识的置位必须返回 `IKB_ERR_UNSUPPORTED` |
| 保留字段 / 保留 flag 位 | 写 `0` | **不得**因非 0 而拒绝（向前兼容） |
| Span `kind` / TLV `tag` | 只写已定义值或私有扩展区 | 未知值按 §4.3 / §5.3 忽略 |

兼容的新增特性（新的 compat 标志、新的 Span kind、新的 TLV tag）不提升 `version`。

### 6.3 原子发布流程

所有写文件操作（转换器输出、合并器输出、设备端按章展开、后台替换）必须保证掉电后不会出现半截文件或“新旧文件都不在”的状态：

- **POSIX（桌面工具）**：写 `<name>.tmp` → `fflush` + `fsync(file)` → `rename(tmp, name)` → `fsync(所在目录)`。
- **FatFS（设备端）**：`f_rename` 在目标已存在时失败，不能原子替换，因此采用 `.tmp` 与 `.bak` 双文件：
  1. 写 `<name>.tmp` → `f_sync`；
  2. 若 `<name>` 已存在：`f_rename(name, name.bak)`；
  3. `f_rename(name.tmp, name)`；
  4. `f_unlink(name.bak)`。
- **开机恢复（设备端，必须）**：扫描书库目录：
  - `<name>` 不存在但 `<name>.bak` 存在 → 改名回 `<name>`（回滚）；
  - `<name>.tmp` 存在 → 校验头部 CRC 与 `file_size`/`total_size`：若 `<name>` 不存在且校验通过则发布，否则删除；
  - `<name>` 与 `<name>.bak` 同时存在 → 删除 `.bak`。
- **恢复范围（必须）**：开机恢复只处理由 inkbook 写出的文件（`*.ikc`、`*.ikb` 及其 `.tmp` / `.bak`），不得对整个目录树套用上述规则。宿主中若有其他模块把 `.bak` 当作**有意保留的上一版备份**（例如进度文件），这些文件必须保持原样。

---

## 7. `libikb` C11 零依赖 API 规范

### 7.1 抽象层与核心类型（`ikb_types.h`）

```c
typedef enum {
    IKB_OK = 0,
    IKB_ERR_INVALID_ARG = -1,
    IKB_ERR_IO          = -2,
    IKB_ERR_NOMEM       = -3,
    IKB_ERR_FORMAT      = -4,   /* 含：文件被截断（读到 EOF）或约束不一致 */
    IKB_ERR_CRC         = -5,
    IKB_ERR_UNSUPPORTED = -6,   /* 含：不支持的版本 / incompat 标志 / 未注入解码器的 JPEG/PNG */
    IKB_ERR_NOT_FOUND   = -7,   /* 含：缺章占位 */
    IKB_ERR_ABORTED     = -8,
    IKB_ERR_LIMIT       = -9
} ikb_err_t;

/* 无状态随机访问 IO：不持有文件位置，多个 reader / 切片可以安全共享同一个 ikb_io_t。
 * read_at：只有读满 n 字节才返回 IKB_OK；读到 EOF 返回 IKB_ERR_FORMAT；其他失败返回 IKB_ERR_IO。
 * write_at / sync：只读场景传 NULL。
 * 多线程宿主（如 FatFS 的 FIL 自带位置）应在适配器内部加锁，完成 lseek+read 的原子组合。 */
typedef struct {
    ikb_err_t (*read_at)(void *ctx, uint64_t offset, void *buf, size_t n);
    ikb_err_t (*write_at)(void *ctx, uint64_t offset, const void *buf, size_t n); /* 可选 */
    ikb_err_t (*get_size)(void *ctx, uint64_t *out_size);
    ikb_err_t (*sync)(void *ctx);                                                 /* 可选 */
    void     *ctx;
} ikb_io_t;

typedef struct {
    void *(*alloc)(void *ctx, size_t size);
    void  (*free)(void *ctx, void *ptr);
    void *ctx;
} ikb_alloc_t;

/* 读端安全预算：0 表示不设该项软上限；传 NULL 使用平台默认预算 */
typedef struct {
    uint32_t max_text_bytes;       /* 默认桌面 16 MiB；MCU 推荐传 512 KiB~1 MiB */
    uint32_t max_spans;            /* 默认 1,048,576 */
    uint32_t max_image_raw_bytes;  /* 默认 4 MiB */
    uint32_t max_meta_bytes;       /* 默认 256 KiB */
    uint32_t max_toc_bytes;        /* 默认 2 MiB */
    uint32_t max_chapters;         /* 默认 65535 */
} ikb_limits_t;

typedef enum { IKB_DITHER_NONE = 0, IKB_DITHER_BAYER4 = 1, IKB_DITHER_FS = 2 } ikb_dither_t;

/* 供写端回调使用的顺序写槽：库内部自动维护写偏移与 CRC-32 */
typedef ikb_err_t (*ikb_sink_fn)(void *sink, const void *buf, size_t n);
```

### 7.2 单章接口（`ikb_chapter.h`）

```c
/* 句柄轻量（< 160 B），可直接放栈上；不持有文件位置 */
ikb_err_t ikc_open_slice(ikc_reader_t *r, const ikb_io_t *io,
                         uint64_t base_offset, uint32_t slice_size,
                         const ikb_limits_t *limits);
ikb_err_t ikc_open(ikc_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits);

/* 开章主力接口：读取并校验 [0x40 .. meta_text_size)，不碰图片区。
 * - RAW：分配 1 块 owner 缓冲（meta_text_size - 0x40 字节），一次 read_at，正文零拷贝；
 * - LZ4_RAW：owner 缓冲 = 结构表与串池 + text_raw_size；scratch 读入 [text_offset .. meta_text_size)
 *   （含末尾 0..3 字节 0 填充，校验填充为 0x00 并与前半段增量计算 meta_text_crc32）；
 *   解压进 owner 尾部后立即释放 scratch。若 scratch_alloc == NULL，自动回退使用 alloc。
 * owner 缓冲由调用方用同一个 alloc->free 释放。 */
ikb_err_t ikc_load_meta_and_text(const ikc_reader_t *r, const ikb_alloc_t *alloc,
                                 const ikb_alloc_t *scratch_alloc,
                                 void **out_owner_buf, ikc_chapter_view_t *out_view);

/* 视图只保存指向磁盘小端字节的指针和条数；表项必须通过以下访问函数显式解码，
 * 禁止对缓冲做结构体强转（避免未对齐访问与字节序依赖）。
 * 注：out_text 与 out_alt 均指向 StringPool 内部切片，**不以 '\0' 结尾**，须按 str_len/alt_len 读取。 */
ikb_err_t ikc_view_span(const ikc_chapter_view_t *v, uint32_t i, ikb_span_t *out);
ikb_err_t ikc_view_footnote(const ikc_chapter_view_t *v, uint32_t i,
                            ikb_footnote_t *out, const char **out_text);
ikb_err_t ikc_view_image(const ikc_chapter_view_t *v, uint32_t i,
                         ikb_image_info_t *out, const char **out_alt);

/* 懒加载单张图：校验 data_crc32 后取原始 Blob（任何 pixel_fmt 均可） */
ikb_err_t ikc_read_image_blob(const ikc_reader_t *r, const ikb_image_info_t *img,
                              void *out_blob, size_t out_cap);

/* 解压并转换原生像素格式（I1/I2/I4/L8）为目标格式；
 * 目标位深低于源时按 dither 量化。JPEG/PNG 返回 IKB_ERR_UNSUPPORTED（由宿主解码器处理，见 §8.4）。 */
ikb_err_t ikc_decode_image(const ikc_reader_t *r, const ikb_image_info_t *img,
                           const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                           void *out_pixels, size_t out_cap);

/* 图片流式写出回调：由 ikc_write 提供 write_fn/sink，库自动维护 write_at 偏移、4B 零填充及 data_crc32。
 * pixel_fmt == NONE 的条目不触发此回调。
 * 字段来源：enc_w/enc_h/stride/pixel_fmt/codec/raw_size/flags/alt 由调用方在 ikc_build_meta_t 中预先声明；
 * data_offset/data_size/data_crc32 由库统计。回调结束后库校验：codec == RAW 时 data_size == raw_size；
 * 原生像素格式时 raw_size == stride * enc_h。压缩方式的选择（min(LZ4, PackBits, RAW)）由调用方完成，
 * 回调只负责写出最终字节。 */
typedef ikb_err_t (*ikc_image_blob_cb)(uint16_t image_index,
                                       ikb_sink_fn write_fn, void *sink, void *ctx);

/* 写出单章 .ikc（自动计算规范布局、对齐填充与双级 CRC-32；校验 Span/插图规则）。
 * 内部使用 ikb_crc32_combine() 合并回填后的表 CRC 与文本段 CRC，不要求 dst 提供 read_at。 */
ikb_err_t ikc_write(const ikb_io_t *dst, const ikc_build_meta_t *meta,
                    ikc_image_blob_cb emit_image, void *emit_ctx,
                    const ikb_alloc_t *scratch_alloc, ikc_header_t *out_hdr);
```

### 7.3 整书与零转码合并接口（`ikb_book.h`）

```c
/* 打开并校验 96 B Header（Level 1）：header_crc32、file_size、flags 一致性与各区段无重叠 */
ikb_err_t ikb_open(ikb_reader_t *r, const ikb_io_t *io, const ikb_limits_t *limits);

/* 校验并遍历 Metadata / TOC（Level 2），两种模式：
 * - scratch_alloc != NULL：整段读入临时缓冲，先验 CRC 再回调，结束即释放；
 * - scratch_alloc == NULL：两遍流式（第一遍用 256 B 栈上块计算 CRC，第二遍逐条 read_at 回调），
 *   零堆、栈 < 512 B；字符串值经 256 B 栈缓冲交付，超长时在 UTF-8 边界截断并置 truncated = true。
 * 回调中的字符串切片均不以 '\0' 结尾，slice_len 为实际交付字节数，total_len 为磁盘原始长度。 */
typedef bool (*ikb_meta_cb)(uint16_t tag, const uint8_t *val, uint16_t slice_len,
                            uint16_t total_len, bool truncated, void *ctx);
typedef bool (*ikb_toc_cb)(uint32_t toc_index, const ikb_toc_entry_t *entry,
                           const char *title, uint16_t slice_len, bool truncated, void *ctx);

ikb_err_t ikb_read_meta(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                        ikb_meta_cb cb, void *ctx);
ikb_err_t ikb_read_toc(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                       ikb_toc_cb cb, void *ctx);

/* 封面读取与原生像素解码（Level 2）：先验 cover_crc32 与 §5.4 合法性；
 * ikb_decode_cover 与 ikc_decode_image 对称（JPEG/PNG 返回 IKB_ERR_UNSUPPORTED）。 */
ikb_err_t ikb_read_cover(const ikb_reader_t *r, ikb_cover_hdr_t *out_hdr,
                         void *out_blob, size_t out_cap);
ikb_err_t ikb_decode_cover(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc,
                           ikb_pixel_fmt_t target_fmt, ikb_dither_t dither,
                           ikb_cover_hdr_t *out_hdr, void *out_pixels, size_t out_cap);

/* 单遍流式校验整个 Chapter Index（Level 2）：index_crc32、缺章约束与非缺章偏移递增；
 * O(n)、零堆、栈 < 512 B（256 B 读块）。不校验 UID 唯一性（写端义务）。 */
ikb_err_t ikb_verify_index(const ikb_reader_t *r);
/* 同一遍校验中逐项回调。entry 只在回调期间有效，整个扫描成功后才能使用收集的结果。 */
typedef void (*ikb_index_cb)(uint32_t index, const ikb_chapter_entry_t *entry, void *ctx);
ikb_err_t ikb_scan_index(const ikb_reader_t *r, ikb_index_cb visit, void *ctx);
/* 可选：UID 唯一性校验，使用 scratch_alloc 分配 4 * chapter_count 字节排序后检查，O(n log n)。
 * 桌面工具（ikb-inspect --verify）调用；MCU 开书路径不需要调用。 */
ikb_err_t ikb_verify_index_uids(const ikb_reader_t *r, const ikb_alloc_t *scratch_alloc);

/* 按下标定位为 O(1)（一次 32 B read_at）。 */
ikb_err_t ikb_get_chapter_entry(const ikb_reader_t *r, uint32_t index, ikb_chapter_entry_t *out);
/* 按 uid 查找为 O(n) 线性扫描（n = chapter_count），返回第一个匹配；需要频繁查找的宿主可以自行建立排序缓存。 */
ikb_err_t ikb_find_chapter_by_uid(const ikb_reader_t *r, uint32_t uid,
                                  uint32_t *out_index, ikb_chapter_entry_t *out);
/* 切片打开章节（返回的 ikc_reader_t 与独立 .ikc 完全一致）；
 * 校验镜像字段一致性；缺章返回 IKB_ERR_NOT_FOUND。 */
ikb_err_t ikb_open_chapter(const ikb_reader_t *r, uint32_t index, ikc_reader_t *out_ch);

/* 流式零转码合并器（4 KiB 恒定拷贝缓冲） */
ikb_err_t ikb_merge_begin(ikb_merger_t *m, const ikb_io_t *dst,
                          const ikb_book_meta_buf_t *meta,
                          const ikb_cover_input_t *cover,
                          const ikb_toc_input_t *toc, uint32_t toc_count,
                          uint32_t expected_chapters, const ikb_alloc_t *alloc);
ikb_err_t ikb_merge_add_ikc(ikb_merger_t *m, const ikb_io_t *ikc_src, bool verify_images);
ikb_err_t ikb_merge_add_missing(ikb_merger_t *m, uint32_t chapter_uid,
                                uint32_t expected_text_raw_size);
ikb_err_t ikb_merge_finish(ikb_merger_t *m);
void      ikb_merge_abort(ikb_merger_t *m);
```

---

## 8. `libreader` 阅读与排版引擎详细设计（v1：横排中英图文混排）

`libreader` 是完全独立于 GUI 框架（不绑 LVGL / SDL）、字体引擎（不绑 FreeType / `stb_truetype`）和图片解码库的纯 C11 阅读内核，唯一依赖是 `libikb`。

### 8.1 内容源抽象（`rd_source.h`）

屏蔽「整书 `.ikb`」与「按章动态加载的 `.ikc` 流（在线阅读客户端）」之间的差异：

```c
typedef struct {
    uint32_t chapter_uid;
    uint32_t text_raw_size;   /* 缺章时为预期值或 0 */
    uint16_t flags;
    bool     missing;         /* 缺章占位 / 尚未下载 */
} rd_chapter_meta_t;

typedef struct {
    uint32_t  (*chapter_count)(void *ctx);
    ikb_err_t (*chapter_meta)(void *ctx, uint32_t index, rd_chapter_meta_t *out);
    /* 打开第 index 章供 libreader 读取；对 .ikb 直接切片，对在线源可读本地 .ikc 或触发拉取。
     * 未就绪返回 IKB_ERR_NOT_FOUND，rd_session 显示“本章未缓存”占位页。 */
    ikb_err_t (*open_chapter)(void *ctx, uint32_t index, ikc_reader_t *out_ch);
    void      (*close_chapter)(void *ctx, uint32_t index, ikc_reader_t *ch); /* 可选 */
    void     *ctx;
} rd_source_t;
```

- 内置 `rd_source_from_ikb()` 初始化时通过 `ikb_scan_index()` 一次完成索引校验和全书字节数统计。传入分配器时，源同时缓存章节 UID 和正文长度前缀和（N 章共 `12N + 8` 字节）。多个会话共享只读缓存，须在关闭所有会话后释放内容源。未传分配器时，每个会话自行批量读取索引并持有数组。
- 内置 `rd_source_from_ikc(&ikc_reader)`：读取单个 `.ikc` 章节文件（便于单测和 CLI 调试）。

### 8.2 字体抽象（`rd_font.h`）

字体分两层：`rd_face_t` 表示某一具体字号与字重的字体，带自己的度量与预热钩子；`rd_font_t` 根据样式解析出最合适的 face。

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
    uint8_t  flags;           /* rd_style_flags_t 组合 */
    uint8_t  heading_level;   /* 0 = 非标题，1..6 */
    uint16_t size_px;         /* libreader 期望的字号（基准字号 × 样式比例） */
} rd_text_style_t;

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
    uint16_t size_px;        /* 实际字号 */
    int16_t  line_height;    /* 标准行框高 (px) */
    int16_t  ascent;         /* 基线到行顶距离 (px) */
    int16_t  em_width;       /* 一个全角汉字宽度 */
    uint8_t  real_styles;    /* 本 face 原生具备的样式位（如真粗体）；缺少的由 libreader 合成 */
    int16_t (*measure_advance)(void *ctx, uint32_t codepoint);
    bool    (*get_glyph)(void *ctx, uint32_t codepoint, rd_glyph_t *out);
    bool    (*prewarm)(void *ctx, const char *utf8, size_t len); /* 可选：给本字号外置 TTF 批量预热 */
    void   *ctx;
} rd_face_t;

typedef struct {
    /* 返回与 style 最接近的 face（宿主只有单一字号时可以总是返回同一个） */
    const rd_face_t *(*resolve)(void *ctx, const rd_text_style_t *style);
    void *ctx;
} rd_font_t;
```

- **字号比例**：`h1 = 1.5×`、`h2 = 1.3×`、`h3 = 1.15×`、`h4..h6 = 1.0×`、`SUP/SUB = 0.7×`（相对基准字号），宿主返回最接近的 face。行高按行内各 face 的最大 `line_height` 计算。
- **生命周期**：`get_glyph` 返回的 `bitmap` 指针有效期到同一 `rd_font_t` 下任意 face 的下一次 `get_glyph` 调用之前。
- 分页阶段（`rd_layout`）**只调用 `measure_advance`**（和可选 `prewarm`），不触发字模光栅化。
- face 的 `real_styles` 缺少 `BOLD` 时，软光栅器执行 1 px 横向 faux-bold 合成（`HEADING` 默认带 `BOLD`）。

### 8.3 v1 横排中英图文混排规格（`rd_layout.h`）

#### (1) 布局配置 `rd_layout_cfg_t`

间距类字段使用 `int16_t`，约定 **`< 0`（如 `-1`）表示按正文 face 自动推导，`0` 表示显式零间距**：

| 字段 | 类型 | 说明 | 推荐默认 |
|---|---|---|---|
| `viewport_w`, `viewport_h` | `uint16_t` | 视口总宽高（含边距） | 如 `684 × 1216` |
| `margin_left/right/top/bottom` | `uint16_t` | 四周边距（px） | `36 / 36 / 40 / 40` |
| `base_size_px` | `uint16_t` | 正文基准字号 | 如 `28` |
| `line_gap` | `int16_t` | 行间距（px；`< 0` 自动取 `line_height * 0.35`） | `-1` |
| `para_gap` | `int16_t` | 段落额外间距（px；`< 0` 自动取 `line_height * 0.6`） | `-1` |
| `indent_em` | `uint8_t` | 段首缩进全角字数（`0` 表示不缩进） | `2` |
| `letter_gap` | `int16_t` | 额外字距（px） | `0` |
| `cjk_latin_gap` | `int16_t` | 中英文/数字混排边界微间距（px；`< 0` 自动取 `em_width / 5`，`0` 关闭） | `-1` |
| `justify` | `bool` | 正文续行两端对齐开关 | `true` |
| `hang_punct` | `bool` | 允许避头标点悬挂（最多 `0.35 em`，要求 `margin_right >= 0.35 em`，否则自动关闭） | `true` |
| `avoid_lone_last_char` | `bool` | 避免段末孤字 | `true` |
| `image_mode` | `uint8_t` | `0=全部显示`, `1=仅行内图`, `2=无图(显示 alt 占位)`, `3=无图(完全隐藏)` | `0` |
| `max_image_h` | `uint16_t` | 块级插图最大高度（`0` = 自动取正文区高度的 65%） | `0` |
| `footnote_style` | `uint8_t` | `0=圆圈数字 ①②…`, `1=[注1]`, `2=隐藏标记` | `0` |

#### (2) 块级与行内语义渲染规则

1. **普通段落**：
   - 首行缩进 `indent_em * em_width`；若源文本段首已以全角空格 `U+3000` 或双半角空格开头，则不再重复缩进。
   - 非页首段前插入 `para_gap`。
   - 空段落（§4.5）渲染为一个 `line_height` 高的空白；`TEXT_VERBATIM` 章节中空段落为零高度（不插入额外 `para_gap`）。
2. **软换行（`U+2028`）**：
   - 立即结束当前行，**不**插入 `para_gap`，**不**应用首行缩进，当前行**不**做两端对齐拉伸（适合诗歌、书信、对联）。
3. **标题（`IKB_SPAN_HEADING`, level 1..6）**：
   - 按 §8.2 比例放大字号，不缩进、不两端对齐、应用 `RD_STYLE_HEADING | RD_STYLE_BOLD`；`level 1` 默认居中（可配左对齐）；段前加 `para_gap * 1.2`、段后加 `para_gap * 0.8`。
   - **孤行保护（Keep-with-next）**：仅当**当前页已有前序非标题内容**且**标题之后仍有下一条目**，但页尾剩余高度不足以容纳标题后的首行正文（或首张图）时，将整个标题块整体推至下一页页首一次（避免对连续多级标题、章末标题或后接超大块级图引发死循环）。
4. **引用块（`IKB_SPAN_QUOTE`）**：
   - 有效嵌套深度取覆盖该段的所有活跃 `QUOTE` Span 的 **`depth = max(arg)`**（不累加）。左侧额外缩进 `depth * em_width`，可用行宽相应收缩；渲染阶段在左侧绘制 2–3 px 竖直灰/黑装饰线。
5. **代码块（`IKB_SPAN_CODE_BLOCK`）**：
   - 使用 `RD_STYLE_CODE`，保留连续空格，`\t` 按 4 空格制表位展开，禁用首行缩进与两端对齐，按字符硬折行；渲染阶段可绘浅灰背景框（L8/I4 下 `0xEC` 浅灰，I1 下细边框）。
6. **水平分隔线（`IKB_SPAN_HR`）**：
   - 替代所标记的空段落，水平居中绘制宽度 40% 的 1–2 px 细线。
7. **脚注（`Footnotes[]`）**：
   - 在 `Text[text_offset]` 之前生成内联注标元素（如 `①`），参与断行宽度计算且与前字粘连（**脚注标不单独落于行首**，按避头标点规则处理）。
   - `rd_layout_page_footnotes()` 零拷贝返回本页出现的所有脚注列表。
8. **插图**（尺寸一律使用 `enc_w/enc_h`）：
   - **行内小图**（`IS_INLINE`）：等比缩放至高度 `<= line_height * 1.2`、宽度 `<= em_width * 4`，作为行内原子元素与文字同行混排、垂直居中对齐；行尾放不下时整图折到下一行。同一文本行可包含多张行内图。
   - **块级插图**：独立成块，`draw_w = min(avail_w, enc_w)`（不放大），再按 `max_image_h` 等比缩小，水平居中；当前页剩余高度不足且非页首时自动换页。若块级图占位符位于段落中间（仅 `TEXT_VERBATIM` 允许），读端在其前后强制拆分：前半段末行按段末处理（不两端对齐），后半段续接时不应用首行缩进、不插入 `para_gap`。
   - **缺图**：`pixel_fmt == NONE`（包括 `SOURCE_MISSING`）的插图按 `image_mode == 2` 的方式绘制 `alt` 占位框；行内缺图按 1 个 `em_width` 宽的占位处理。
   - **整页图**：只由 `Images[].FULL_PAGE` 决定——该图前后强制分页，忽略边距直接适配整个 `(viewport_w, viewport_h)`。`IKC1.PAGE_IMAGES` / `IKB1.PAGE_IMAGES` 只作提示（如切换到漫画模式 UI），写端必须在每张满屏图上置 `FULL_PAGE`。
   - JPEG/PNG 图的排版与原生格式完全相同，像素在首次显示时经 §8.4 解码器获得。
9. **默认可忽略码点**：按 §4.5 规则 9 零宽处理，`rd_shape_line()` 不为其生成字形。

#### (3) 中英文断行（CJK Kinsoku）与两端对齐算法

**禁则字符表**：

| 类别 | 字符 |
|---|---|
| 避头（不得出现在行首） | 全角：`，。、．！？；：‥…—～·・’”」』】〕〗〙〛）］｝〉》％‰℃`；半角：`,.!?;:)]}%'"`；以及脚注注标 |
| 避尾（不得出现在行尾） | 全角：`‘“「『【〔〖〘〚（［｛〈《￥＄＃`；半角：`([{$£¥#` |
| 不可分割序列 | `——`、`……`、`⋯⋯`（整体参与断行，内部不得断开） |

- **避头处理**：当下一个字符为避头标点且超出当前行宽时，若 `hang_punct` 开启，先允许最多 `0.35 * em_width` 的悬挂超限；仍放不下时，将前一个安全断点之后的字连同该标点一起推至下一行（本行其余空间由两端对齐吸收）。
- **避尾处理**：避尾标点禁止滞留行尾，强制随下一个字一起折入下行。
- **西文断词（UAX #14 最小子集）**：
  - **Word 字符**：Unicode 拉丁字母（`U+0041..U+024F`、`U+1E00..U+1EFF`）、希腊字母（`U+0370..U+03FF`）、西里尔字母（`U+0400..U+04FF`）、ASCII 数字、组合附加符（`U+0300..U+036F`）、夹在字母之间的撇号 `'` `’`、夹在数字之间的 `.` `,`；连续 Word 字符构成一个不可分割的 Word。
  - **断点**：空格之后；`-`（`U+002D`）、`U+2010` 之后（前后都是字母时）；`U+00AD` 软连字符处（断开时在行尾绘制 `-`，不断开时不显示）。
  - 行尾放不下整个 Word 时整词折入下行；仅当单个 Word 宽度超过整行可用宽度时，才在字符边界硬切。
  - 行首和行尾的空格不参与宽度计算，也不绘制。
- **中英混排间距**：在 CJK 字符与 Word 的边界插入 `cjk_latin_gap`；若源文本在该边界已有空格，则不再额外插入。
- **整数两端对齐**：只对自动折行的正文续行生效（段末、软换行、标题、代码块、居中/右对齐行关闭）。
  - 剩余像素 `slack = avail_w - used_w` 先分给西文词间空格，每个空格最多额外 `+0.5 em`；
  - 余下部分用 Bresenham 整数累加，均匀分摊到 CJK 字符间隙（不在西文单词内部插入字距）；
  - 当 `slack > avail_w * 0.35` 时（如超长西文单词折行留出大空洞），放弃拉伸，按左对齐显示。
- **段末孤字**（`avoid_lone_last_char`）：若段落最后一行只剩 1 个 CJK 字（不计标点），且同时满足以下 3 项守卫条件时，从上一行拉 1 个字下来：
  1. 本段至少 2 行，且上一行是以自动折行结束（不是 `U+2028` 显式软换行）；
  2. 拉走 1 字后，上一行的新剩余空白 `slack <= avail_w * 0.35`；
  3. 拉走 1 字后，上一行新的末尾字符不是避尾标点。

#### (4) 稳定锚点与低内存数据结构

- `rd_layout_t` **不复制任何正文字符串**，仅保存定长数组：
  - `rd_item_t items[]`：每行/每块固定约 24 B（`text_offset`, `text_len`, `x`, `y`, `w`, `h`, `kind`, `flags`, `image_index`, `extra_px`）。其中 `image_index` 仅在 `kind == RD_ITEM_BLOCK_IMAGE` 时指向块级插图；文本行（`RD_ITEM_TEXT_LINE`）中可含 0、1 或多个行内 `U+FFFC` 图，由 `rd_shape_line()` 顺序匹配 `Images[]` 并逐个回调 `on_image`。
  - `uint32_t page_starts[]`：每页在 `items[]` 中的起始下标。
- **行内字形与行内图坐标不存储**：由 `rd_shape_line(layout, item, cb)` 根据同样的输入（正文、Span、Images、face、配置、`extra_px`）确定性重算。排版阶段、内置光栅器、绘制回调三方共用这一个实现，保证测量结果与渲染结果完全一致。
- 内存估算：10,000 汉字的普通章节，按正文宽 612 px、字号 28 px 计算约每行 21 字，加上段末不满行共约 500–600 行，`rd_layout_t` 总占用约 **14 KiB**。
- **重排定位**：调字号/换字体/改边距后重新 `rd_layout_build()`，再调用 `rd_layout_page_at(&layout, anchor_utf8_offset)`，对 `page_starts` 做 `O(log P)` 二分查找，回到包含锚点的页。锚点的保存与更新规则见 §8.5。

### 8.4 渲染管线（`rd_render.h`）

1. **下层：绘制原语回调 `rd_draw_ops_t`**（适合接 LVGL / GPU / 自定义驱动）：
   - `on_glyph_run(x0, baseline_y, const rd_glyph_pos_t *glyphs, uint16_t n, const rd_face_t *face, uint8_t style_flags, ctx)`：`rd_glyph_pos_t { uint32_t codepoint; int16_t x; }`，`x` 为已应用两端对齐、混排间距、字距后的**最终坐标**，宿主无需重做任何排版计算（`SUP`/`SUB` 通过拆分为带偏移 `baseline_y` 的独立 run 表达）；
   - `on_rect(x, y, w, h, gray_l8, filled, ctx)`（用于引用竖线、代码块背景/边框、分隔线、下划线、删除线与缺图占位框）；
   - `on_image(x, y, draw_w, draw_h, image_index, const ikb_image_info_t *info, ctx)`（块级图与行内图统一走此回调）。
2. **图片解码器注入 `rd_image_decoder_t`**（JPEG/PNG 等 `libikb` 不解码的格式）：
   ```c
   typedef struct {
       uint8_t *pixels;          /* L8 */
       uint16_t width, height, stride;
   } rd_bitmap_t;

   typedef struct {
       /* 把 blob 解码为 L8；解码器应尽量输出接近 want_w × want_h 的尺寸（如 JPEG 1/2/4/8 降采样），
        * 最终缩放由 libreader 完成。 */
       ikb_err_t (*decode)(void *ctx, const ikb_image_info_t *info,
                           const uint8_t *blob, size_t blob_len,
                           uint16_t want_w, uint16_t want_h, rd_bitmap_t *out);
       void      (*release)(void *ctx, rd_bitmap_t *bmp);
       void     *ctx;
   } rd_image_decoder_t;
   ```
   - ESP 宿主可以接 `esp_jpeg` / TJpgDec / PNGdec；桌面使用 `apps/reader/image_stb.c`。
   - 未注入解码器时，JPEG/PNG 图显示 `alt` 占位框。
3. **上层：内置纯 C11 软件光栅化器 `rd_raster_page()`**（推荐用于墨水屏与桌面仿真器）：
   - 帧缓冲抽象 `rd_fb_t`：`{ uint8_t *pixels; uint16_t width, height, stride; ikb_pixel_fmt_t fmt; /* L8 / I4 / I1 */ }`。`I4` 对应 GC16 面板原生格式，684×1216 下约 406 KiB，可直接送入 EPD 驱动。
   - 只解码**当前页出现的插图**（内部带小容量单章已解码图片缓存，如最近 2–4 张，避免相邻翻页重复解图）。
   - **缩放规则**（纯整数）：
     - 未抖动的 `L8`/`I4`/`I2`：放大或小幅缩小用整数双线性；缩小超过 2× 时用 box 面积平均；
     - `I1`：最近邻；
     - `DITHERED`：绘制尺寸等于编码尺寸时 1:1 拷贝；需要缩放时先做 box 面积平均得到 L8（把原抖动“平均掉”），再按目标帧缓冲重新量化，避免摩尔纹。
   - **输出量化**：输出到 `I4`/`I1` 帧缓冲时，对非 `DITHERED` 图片使用 4×4 Bayer 有序抖动；文字抗锯齿与 `I1` 二值模式均由纯整数运算完成，无浮点依赖。
   - 单页 `684×1216` 光栅化耗时估算为个位数到十余毫秒（待 M4 实测）。

### 8.5 阅读会话（`rd_session.h`）

- **阅读位置**：`rd_position_t { uint32_t chapter_uid; uint32_t text_offset; }`，与字号、字体、边距无关，供宿主持久化；**禁止**以页码作为持久化位置。
- **锚点规则**：会话单独保存 `anchor`，取值为最近一次**翻页或跳转**后页首的 `text_offset`。重排（调字号、换字体、改边距、切换插图模式）只读取 `anchor`、不更新它。因此连续调整字号 N 次再恢复原字号，页首偏移与最初完全一致。
- **跨章翻页**：向后翻过章末时打开下一章并显示第 1 页；向前翻过章首时需要对上一章完整执行一次 `rd_layout_build()` 后显示最后一页。会话可以按配置保留相邻章节的排版结果（`keep_adjacent_layouts`），用内存换翻页延迟。
- **缺章**：`open_chapter` 返回 `IKB_ERR_NOT_FOUND` 时显示“本章未缓存”占位页，并通过回调通知宿主（宿主可以借此触发拉取）。打开或跳转时传入的目标字节偏移保留到补章成功，等待期间 `rd_session_get_position()` 返回该目标，`rd_session_get_page_info()` 描述占位页。
- **重载**时 `rd_session_reload_chapter()` 先在临时槽完成打开、校验与排版，成功后才替换当前章节并清空图片缓存。重载已可读章节时，宿主需允许同章同时打开两个句柄，并为新旧正文和排版结果短暂共存预留空间。读取或排版失败可直接重试，原章节在此期间仍可阅读。
- **全书进度**：`(之前各章 text_raw_size 之和 + 本章 text_offset) / 全书 text_raw_size 之和`；缺章使用索引中的预期值，没有预期值时按 0 计。
- **图片缓存**：单章已解码图片 LRU（默认 2–4 张），切章时清空。
- **刷新提示**：`rd_page_info_t` 提供 `has_images` 与 `refresh_hint`（`RD_REFRESH_FAST` 用于纯文字页、`RD_REFRESH_GC16` 用于含图页或每隔 N 页的全刷），具体波形由宿主驱动决定。

---

## 9. 默认参考阅读器实现与 CLI 工具设计

### 9.1 `ikb-render`（无头 CLI 渲染器，零图形库依赖）

```sh
ikb-render book.ikb --chapter 0 --page 0 --font MiSans.ttf --size 28 \
           --width 684 --height 1216 --fmt l8 --out page0.png
```

- 直接复用 `libikb + libreader`（JPEG/PNG 通过 `image_stb.c` 解码），将指定页面光栅化为 PNG 或 PGM，并打印 `open / read / layout / img / raster` 耗时与本页脚注摘要。
- `--fmt l8|i4|i1` 选择帧缓冲格式。
- 用作排版回归测试与自动化视觉对比基线（CI 无需显示器即可运行；期望输出存放于 `tests/testdata/`）。

### 9.2 `ikb-reader`（SDL2 桌面墨水屏仿真阅读器）

```sh
ikb-reader book.ikb --font MiSans.ttf --size 28 --width 684 --height 1216 --scale 0.75
```

- **后端**：SDL2，将 `libreader` 软光栅出的 `L8` / `I4` / `I1` 帧缓冲直接上传至 SDL Texture 渲染，**与 ESP32 墨水屏共享同一份排版与光栅代码**。
- **交互设计**：
  - `← / →` 或鼠标点左/右三分之一区域翻页（跨章自动衔接）；
  - `T` 打开/关闭多级目录列表并跳转；
  - `+ / -` 动态调整字号，验证 §8.5 锚点规则（反复调整后回到原字号，页首不变）；
  - `I` 循环切换插图模式（全部 / 仅行内 / 无图占位 / 无图隐藏）；
  - `N` 弹出查看当前页全部脚注；
  - `B` 在 `L8`、`I4`（16 阶灰度）与 `I1`（纯黑白二值）之间切换渲染预览；
  - `G` 开关调试叠层（页边距框、行框、插图框，以及底部 `read / layout / img / raster` 耗时 HUD）。

### 9.3 纯 C 命令行工具集（`tools/`）

| 工具 | 外部依赖 | 核心能力 |
|---|---|---|
| `ikb-inspect` | 零依赖 | 解析并打印 `.ikb`/`.ikc` Header、Metadata TLV、多级 TOC、Chapter Index（含缺章）、每图格式/压缩率；`--verify` 执行全量 4 级 CRC、规范布局、flags 一致性、Span/插图规则、镜像一致性与 UID 唯一性（`ikb_verify_index_uids`）校验；`--extract <dir>` 将正文与插图解包到目录（原生灰度图导出为 `.pgm`，直通图导出为 `.jpg`/`.png`） |
| `ikb-merge` | 零依赖 | `--pack` 将多份 `.ikc` + 目录/元数据/封面零转码拼成 `.ikb`（`--missing <uid>[:size]` 写缺章占位，`--verify-all` 校验全部图片 CRC）；`--split` 从 `.ikb` 零转码拆出全部 `.ikc` |
| `txt2ikb` | 零依赖 | UTF-8 TXT 章节启发式识别、段落规范化（空行折叠，§4.5）、默认 `512 KiB` 段落边界拆章（`--max-chapter-bytes` 可配）、LZ4 压缩输出 `.ikb` |
| `epub2ikb` | 仅 `third_party/` 单头文件 | `miniz` 解包 EPUB → 自研流式 XHTML 状态机提取 `Spans`/`Footnotes`/`Images`（插入 `U+FFFC`、`<br/>` 转 `U+2028`）→ `stb_image`/`stb_image_resize2` 下采样转 `I4`（`--image-width`、`--dither none\|bayer\|fs`，默认 `none`）+ `min(LZ4, PackBits, RAW)` → 输出 `.ikb` |

所有写文件的工具都支持 `SOURCE_DATE_EPOCH` 与 `--timestamp`（§5.3），并按 §6.3 原子发布。

---

## 10. ESP32-S3 / ESP32-S31 资源预算与宿主集成

### 10.1 典型内存与栈预算（MCU 端，估算，待 M4 实测）

| 模块/操作 | 栈占用 | 堆 / PSRAM 峰值 | 说明 |
|---|---:|---:|---|
| `ikb_open` / `ikc_open` | < 256 B | 0 B | 仅读 96 B / 64 B 头并验 CRC |
| `ikb_verify_index` | < 512 B | 0 B | 256 B 栈上读块，单遍流式校验 `index_crc32`、缺章约束与偏移递增；O(n)，不含 UID 唯一性 |
| `ikb_read_meta` / `ikb_read_toc`（流式模式） | < 512 B | 0 B | `scratch_alloc == NULL` 时两遍流式；超长字符串截断交付 |
| `ikc_load_meta_and_text`（30 KiB 章节） | < 384 B | RAW：~30 KiB；LZ4：峰值 ~48 KiB（owner ~30 + scratch ~18），稳态 ~30 KiB | 零图片 I/O；scratch 在解压后立即释放（§7.2） |
| `ikc_decode_image`（`600×400 I4` → `L8`） | < 384 B | ~120 KiB（`I4`）或 ~240 KiB（`L8`） | 仅翻到含图页时单张触发；原生格式无额外解码工作区 |
| JPEG 直通图（宿主解码器） | 视解码器 | 解码器工作区（如 TJpgDec 约数 KiB）+ Blob + 输出 L8 | 仅在线直通路径；首次显示该页时触发 |
| `rd_layout_build`（30 KiB 中文单段） | < 512 B | 峰值 18.25 KiB，完成后 12.25 KiB | 桌面回归样本，内置字体 28 px，684×1216 |
| `rd_layout_build`（约 512 KiB 中文单段） | < 512 B | 峰值 578 KiB，完成后 386 KiB | 同上。仅计排版器申请的堆，不含正文、字体、帧缓冲和分配器开销 |
| `ikb_merge`（`.ikc` → `.ikb`） | < 512 B | 4 KiB 拷贝缓冲 + `N × 32 B` 索引 | 500 章索引仅 16 KiB |
| `rd_raster_page`（`684×1216`） | < 512 B | ~812 KiB（`L8`）/ ~406 KiB（`I4`）/ ~102 KiB（`I1`） | 推荐 `I4`，复用宿主现有单帧显示缓冲 |

断行只保留相邻两行和可回退的文本游标，临时工作区与段长无关。结果数组随行数和页数增长，扩容时新旧数组短暂共存。表中排版数据由 `test_long_paragraph_layout_budget` 测得，实际预算取决于正文、字形宽度和视口。

> 开章总耗时通常由 SD 卡 I/O 主导（数十 KiB 级读取约 10 ms 量级），解压与 CRC 为次要项。

### 10.2 外部宿主演进模式（参考）

嵌入式宿主通常可按三步渐进接入：
1. **接入 `libs/ikb`**：用 `.ikc` 替代私有单章缓存，用 `.ikb` 替代本地整书归档；支持零转码合并 `.ikc → .ikb`（含缺章占位）。
2. **注入平台适配**：实现带锁的 FatFS `ikb_io_t`、PSRAM `ikb_alloc_t`、`.tmp/.bak` 原子发布开机恢复（§6.3）与可选的 JPEG/PNG `rd_image_decoder_t`（§8.4）。
3. **接入 `libs/reader`**：实现 `rd_source_t` 与 `rd_font_t`/`rd_face_t`，让本地书库与在线流式章节共享同一套横排与 `I4` 软光栅管线。

具体到外部在线阅读协议与 ESP32-S31 实机固件的详细集成方案、云端 UTF-16 进度核对与实机压测计划，见独立文档 [integration-weread.md](integration-weread.md)。

---

## 11. 分阶段实施路线图

| 阶段 | 交付内容 | 验收标准 |
|---|---|---|
| **M1: `libikb` 核心与基础 CLI** | `libs/ikb`（CRC-32 + combine、PackBits、LZ4_RAW、I1/I2/I4/L8 与抖动、IKC1/IKB1 读写、规范布局与 flags 一致性校验、`ikb_decode_cover`、`ikb_verify_index`、缺章占位与零转码合并）、`libs/ikb/port`、`ikb-inspect`、`ikb-merge`、`test_codec`、`test_format`、`tests/fuzz/`、`tests/testdata/` 首批样本 | C11 `-Wall -Wextra -Werror` 零警告通过；往返/零转码拼接/缺章/截断/越界/单字节 CRC 篡改测试全部通过；LZ4 产出可被参考实现 `LZ4_decompress_safe` 解码；ASan+UBSan 下各 fuzz 入口连续运行 1 小时无崩溃；ESP-IDF 组件可独立编过 |
| **M2: `libreader` v1 与无头渲染** | `libs/reader`（`rd_source`、`rd_font`/`rd_face`、CJK 避头尾、西文断词、两端对齐、块级/行内样式、脚注、行内/块级插图、`rd_shape`、软光栅器 L8/I4/I1、图片解码器注入、`rd_session`）、`ikb-render` CLI、`test_reader` | `ikb-render` 可将含标题/软换行/引用/代码块/脚注/多行内图/块级插图的测试 `.ikb` 正确渲染，并与 `tests/testdata/` 中的期望 PGM 一致；避头尾用例覆盖 `“”‘’`、`——`、`……`；`TEXT_VERBATIM` 用例覆盖 `\n\n` 零高空段落、段中块级图拆分、等长控制字符替换与 §4.5 偏移换算；连续调整字号 N 次后恢复原字号，页首偏移不变 |
| **M3: 桌面 `ikb-reader` 与转换器** | `apps/reader/main_sdl.c`（SDL2 684×1216 仿真器）、`image_stb.c`、`txt2ikb`、`epub2ikb` | 真实中文图文 EPUB 与长篇 TXT 可一键转 `.ikb`，在 `ikb-reader` 中流畅翻页、弹目录、调字号、查脚注、切换灰度/二值预览；相同输入两次转换输出逐字节一致 |
| **M4: 嵌入式实机集成与压测** | 外部固件集成（参见 [integration-weread.md](integration-weread.md)）、FatFS 适配器、§6.3 开机恢复与 ESP32-S31 实机性能采集 | 用实测数据替换 §3.3、§8.4、§10.1 中的全部估算值；掉电注入测试下书库无半截文件 |

---

## 12. 修订记录与待决问题

### 12.1 修订记录

| 版本 | 日期 | 说明 |
|---|---|---|
| r1 | 2026-12-29 | 初稿（`b45f37f`） |
| r2 | 2026-12-29 | 依据 [design-review.md](design-review.md) 全面修订（`0b1134e`） |
| r3 | 2026-12-29 | 依据 [design-r2-review.md](design-r2-review.md) 完成二轮修订（`63daa7f`） |
| r4 | 2026-12-29 | 依据 [design-r3-review.md](design-r3-review.md) 完成三轮修订（v1.0 冻结候选） |

r3 主要变更（括号内为二轮评审编号）：

- **格式规范修正**：
  - 修正 `IKC1.text_raw_size` 与 `U+FFFC` 占位矛盾（`R2-H1`）；
  - 块级 Span `kind` 顺排为 `1..5`（`6..7` 预留 v2），移除 r1 历史空洞（`R2-L2`）；
  - 明确章末不留空段落、转换器忽略章尾 `<hr/>`（`R2-M1`）；
  - 明确 §3.1 控制字符约束优先于 `TEXT_VERBATIM`，且规范化必须保留 `U+00AD`/`U+2028`/`U+200D`（`R2-M2`）；
  - 补齐 `flags` 存在位一致性、Cover 头部校验、`meta_size` 语义、非缺章偏移严格递增、半缺章禁令与缺章 TOC `text_offset = 0`（`R2-M3`、`R2-M4`）；
  - TOC 层级步进改为写端应当规范化、读端宽容不拒整书（`R2-L3`）。
- **`libikb` API 修正**：
  - `ikc_image_blob_cb` 改用 `ikb_sink_fn` 适配无状态 `ikb_io_t`，引入 `ikb_crc32_combine()` 支持只写 `dst`（`R2-H2`）；
  - `ikb_read_meta` / `ikb_read_toc` 增加 `scratch_alloc`，补齐 `ikb_decode_cover` 与 `ikb_verify_index`（`R2-H3`）；
  - `ikc_load_meta_and_text` 明确 `LZ4_RAW` 读入末尾 0 填充与 `scratch_alloc == NULL` 回退；`ikc_view_image` 补 `out_alt` 并注明串池指针非 NUL 结尾（`R2-M5`）。
- **`libreader` 细化**：
  - 将 `prewarm` 移至 `rd_face_t`（`R2-M6`）；
  - 补齐单行多行内图、嵌套 `QUOTE` 取 `max(arg)`、块级图禁套 `HEADING`/`CODE_BLOCK`、标题 Keep-with-next 守卫、段末孤字 3 项守卫与 `-1` 自动间距约定（`R2-M7`）。
- **文档解耦**：将 WeRead / 特定固件集成内容全部拆出至 [integration-weread.md](integration-weread.md)（`R2-L1`、`R2-L4`）。

r4 主要变更（括号内为三轮评审编号）：

- **`TEXT_VERBATIM` 偏移等长**：
  - 控制字符清洗改为等长替换（`R3-H2`）；
  - 段落分隔保留源文本原样，VERBATIM 下空段落零高度；块级图在 VERBATIM 下不要求独段，读端强制拆分（`R3-H3`）；
  - 新增默认可忽略码点的零宽渲染规则（`R3-H2`）。
- **缺图可修复**：新增 IKC1 `HAS_MISSING_IMAGES` 与 Images `SOURCE_MISSING`（`R3-H5`）。
- **`libikb` API**：
  - `ikb_verify_index` 改为单遍 O(n) 且不含 UID 唯一性，新增可选 `ikb_verify_index_uids`；修正 §10.1 栈预算矛盾（`R3-H1`）；
  - `ikb_read_meta` / `ikb_read_toc` 增加零堆两遍流式模式（`R3-M6`）；
  - 明确 `ikc_write` 图片字段的来源与写后校验（`R3-M5`）。
- **规则修正**：开机恢复只处理 inkbook 文件（`R3-M2`）；Cover `cover_size > 16` 两处统一（`R3-L1`）；UID 唯一性明确为写端义务（`R3-H1`）。

### 12.2 待决问题

1. **ESP32-S31 实机性能基线**：§3.3、§8.4、§10.1 的全部性能数字为估算，待 M4 上板实测回填。
2. **外部在线源特定事项**：WeRead 进度计数口径核对、`.wrz` 保留策略、libweread 依赖方向与导出范围等决策，见 [integration-weread.md](integration-weread.md) §0 与 §8。
