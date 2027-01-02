# InkBook × WeRead / 跨平台墨水屏五仓集成指南

本文档记录五仓解耦架构下，`inkbook`（`.ikb` / `.ikc`、`libikb`）、`ibreader`（排版软光栅引擎、跨平台 `PAL` 与声明式微 UI）、`libweread`（微信读书协议与离线缓存核心）、`weread-app`（跨平台微信读书客户端与 `ibreader` 插件）以及嵌入式硬件宿主固件 **`eink-firmware`**（原 `weread-firmware`；目标硬件覆盖 ESP32-S31 470、ESP32-S3 397，应用层同步支持树莓派 Linux E-Ink 与桌面 SDL2 仿真）的集成方案、迁移路径与实机验收计划。

`inkbook` 主规范 [`docs/design.md`](design.md) 保持协议中立；所有与 WeRead、`.wrz`、云端进度同步及特定硬件相关的约定均集中于本文档。

### 五仓拓扑与职责边界（2026-12-29 拍板冻结）

| 仓库 | 角色定位 | 依赖 |
|---|---|---|
| **`PseudoPower/inkbook`** | `.ikb` / `.ikc` 二进制容器标准、`libikb` 编解码与零转码合并器、`epub2ikb` / `txt2ikb` 工具链 | 零外部依赖 |
| **`PseudoPower/ibreader`** | 零浮点中日英混排与 `L8/I4/I1` 软光栅引擎、跨平台 `PAL (infra)`、声明式墨水屏五视图 UI、开箱即用本地阅读器 | `inkbook` |
| **`PseudoPower/libweread`** | 微信读书协议、登录续期、v2 缓存、`.wrz/.wrc → .ikc` 展开、`book.ikb` 合并、`WRP/WRQ` 进度同步状态机 | `inkbook`（可选 `WR_WITH_IKB`，**不依赖 `ibreader`**） |
| **`PseudoPower/weread-app`** | 维护 `weread_provider` 和 `rd_source_weread`，协调缺章下载、刷新与进度事件。独立客户端、动态插件和 ESP-IDF 静态组件共用这套适配 | `libweread` + `ibreader` |
| **`PseudoPower/eink-firmware`** | 纯硬件 BSP（S31 `EPDiy` 4bpp / S3 `SSD1677` 1bpp）、电源休眠卸卡、`ibreader PAL` 板级端口与极简系统 UI | `inkbook` + `ibreader` + `libweread` + `weread-app` |

> **适用范围**　本文记录目标架构和验收条件。§8 记录迁移前的固件行为。D1–D3 的评审背景见 [r3 评审](design-r3-review.md)，D4 明确拆仓后的适配器归属。

---

## 0. 已拍板的关键决策

| ID | 决策 | 已确认方案 | 备选（未采用） |
|---|---|---|---|
| D1 | `.wrz` 与 `cache/img/` 在展开为 `.ikc` 后是否保留 | **保留 `.wrz`**，作为重新展开的唯一数据源（格式升级、补图、转换器修复时使用）；`cache/img/` 不主动删除，交给账号图片缓存的 LRU 淘汰 | 展开成功后删除 `.wrz`，省空间，但缺图无法修复、格式升级只能重新联网下载 |
| D2 | `.wrz → .ikc` 展开代码放在哪里 | `libweread` 内的可选模块 `src/ikc/wr_ikc.c` 由 `WR_WITH_IKB` 控制（CMake 和 Kconfig）。开启后依赖 `libikb`，关闭时保留原有行为 | 放在 `eink-firmware` 侧做适配层，libweread 完全不感知 inkbook |
| D3 | 合并出的 `book.ikb` 可以导出到哪里 | **加密书只留在账号缓存目录**（`books/<book_dir>/v<version>/book.ikb`）；只有未加密章节（`.wrz` 无 `encryptKey`）组成的书和用户自传书（`CB_*`）允许导出到用户可见目录 | 不限制导出（版权与服务条款风险较高） |
| D4 | 谁实现 `rd_source_weread` | 按**方案 B**，由 `weread-app` 将 `libweread` 的章节数据适配为 `ibreader` 的 `rd_source_t` | 让 `libweread` 依赖 `ibreader`，或在 SDK 仓库内另建适配库 |
| D5 | 微信读书与本地阅读是否合为一个应用 | **两个独立应用，共用阅读内核**（2027-01-02）。分工见[伴随文件格式 §11](companion-formats.md#11-应用分工) | 在“阅读”里直接接入微信读书：登录、联网或接口故障会影响本地阅读 |

### 依赖边界（D4）

`inkbook` 定义持久化格式。`libweread` 和 `ibreader` 分别负责提供内容与显示内容，两者互不依赖。CLI 和下载器可以单独使用 `libweread`，本地阅读器也可以独立打开 `.ikb`。

- `libweread` 提供目录、章节数据、缓存状态和进度同步能力。无论 `WR_WITH_IKB` 是否开启，其构建和公共头文件都不需要 `ibreader`。
- `ibreader` 定义 `rd_source_t` 和 Provider 接口，管理阅读会话、分页、光栅化与通用预渲染。
- `weread-app` 负责两侧的事件和类型转换。三种交付形态共享一个适配器，固件只接入宿主能力。若将来有第二个独立调用方需要复用这层适配，再评估单独拆库。

---

## 1. 集成目标：统一章节缓存与本地书库

| 现有格式 | 现状痛点 | 迁移至 InkBook 后的替代方案 |
|---|---|---|
| `.wrc`（ZIP32 STORE 单章图文） | 开章反复扫 ZIP + 解析 XHTML + 一次性解码全章彩色 JPEG/PNG，耗时与 PSRAM 峰值高 | **`.ikc`（`IKC1`）**：单次顺序读前半段，开章零读图、按页懒解码 |
| `.wrt`（`WRT1` 纯文本快照） | 丢弃标题层级、脚注、插图和行内小图，与 `.wrc` 双份共存占空间 | **废弃 `.wrt` / `.wrc` 双轨**，统一由单一 `.ikc` 替代（迁移见 §2.5） |
| `.wrz`（`WRZ1` 原始包） | 适合联网快存、保留加密出版书原始响应 | **保留不变**（D1）：作为联网落盘层与重新展开的数据源 |
| 本地 `.epub` / `.txt` / `.ebook` | 设备端解析 EPUB 较重；`.ebook` 缺富文本语义与 4-bit 灰度 | 本地书库原生支持 **`.ikb`（`IKB1`）**，PC 端通过 `epub2ikb`/`txt2ikb` 预转换 |

---

## 2. 阶段 A：`.wrz → .ikc` 离线展开

### 2.1 存储布局与命名

沿用 libweread v2 目录布局（已核对 `weread_store.h`）：

```text
<cache_dir>/<account>/
  cache/img/<key>.<ext>                         # 账号级图片缓存（.wrz 保存时趁 tar URL 有效预热）
  covers/<cover_key>.<ext>
  books/<book_dir>/v<version>/
    toc.jsonl
    book.epub                                   # 旧整书归档（兼容）
    book.ikb                                    # 新：已缓存章节合并结果（§3）
    chapters/<uid/256>/<uid>[t].{wrz,ikc,wrc,wrt}
```

- **命名**：`.ikc` 与 `.wrz` 保持同一规则，TXT 格式书使用 `<uid>t.ikc`。需要修改 `wr_store_chapter_path()` 中的 `is_txt_ch` 判断，把 `ikc` 加入其中。
- **wr_store 配套修改**：
  - 本地缓存统计（目前统计 `.wrc` / `.wrz` 数量）增加 `.ikc` 计数；
  - `wr_store_delete_book_cache()` 的固定删除列表目前只有 `book.epub*` 和 `offline.*`，必须加入 `book.ikb`、`book.ikb.tmp`、`book.ikb.bak`。`chapters/` 目录会被整体删除，章节级 `.ikc` 自动覆盖。

### 2.2 章节查找顺序（按章）

`libweread` 按以下顺序解析指定账号、书籍和版本下的章节 `uid`。`weread-app` 的同步开章只读取可立即使用的内容。需要迁移、展开或联网时，按 §6.2 转到后台任务，避免阻塞翻页。

1. `chapters/.../<uid>.ikc`：最新的展开结果；若置了 `HAS_MISSING_IMAGES`，仍然使用，但按 §2.4 安排后台补图。
2. `book.ikb` 中该 `uid` 对应的**非缺章**条目（用 `ikb_find_chapter_by_uid`）。`book.ikb` 里的缺章占位不算命中，继续向下查找。
3. `book.epub`（旧归档，兼容）。
4. `<uid>.wrc`：旧缓存，按 §2.5 离线迁移为 `.ikc` 后再打开。
5. `<uid>.wrz`：离线展开为 `<uid>.ikc`（§2.3）。
6. 联网拉取 `.wrz` 并展开。

> 合并 `book.ikb` 成功后，已合并的 `<uid>.ikc` **可以**删除以节省空间：它们与 `book.ikb` 内的嵌入块逐字节相同，需要时可用 `ikb-merge --split` 还原。若之后重新展开出新的 `<uid>.ikc`，按第 1 步优先使用新文件。

### 2.3 libweread 元素到 IKC1 的映射

`.wrz` 展开时复用 libweread 现有的元素解析流程（`wr_book_read_elements` 的离线变体）。已核对的源码行为：

- 文本偏移指向 `strip_html_to_text` 输出的**纯文本流**；
- 块级标签（`p`、`div`、`blockquote`、`section`、`article`、`pre`、`h1..h6`）之间写入 `\n\n`，`hr` 写入 `\n\n`，`br`、`li`、`tr`、`dt`、`dd` 写入 `\n`；相邻请求取最大值；
- 文本流开头和结尾都不写换行；
- 插图在文本流中**零宽**（`wr_image_ref_t.text_offset` 指向插入点）；
- 元素事件只有：段落开始/结束、文本、标题（带级别）、换行、块级图、行内图、脚注（`note`）。

映射规则（`.ikc` 置 `TEXT_VERBATIM`，“源文本流”即上述纯文本流）：

| libweread 事件 / 文本 | IKC1 表示 | UTF-16 长度 |
|---|---|---|
| 文本流字节 | 原样写入 `Text`（控制字符按 design.md §4.5 规则 7 等长替换） | 不变 |
| 段落分隔 `\n` / `\n\n` | 原样保留；`\n\n` 之间的空段落在 VERBATIM 下零高度渲染 | 不变 |
| `WR_ELEMENT_LINE_BREAK` 后紧跟的**单个** `\n` | 替换为 `U+2028`；若与段落分隔合并成 `\n\n`，保留为段落分隔，不产生软换行 | 不变 |
| `WR_ELEMENT_HEADING(level)` … `PARAGRAPH_END` | `IKB_SPAN_HEADING`，`arg = clamp(level, 1, 6)` | — |
| `WR_ELEMENT_IMAGE` | 在插入点写入 `U+FFFC`（可以位于段落中间，读端强制拆分），`IS_INLINE = 0` | +1（换算公式扣除） |
| `WR_ELEMENT_INLINE_IMAGE` | 在插入点写入 `U+FFFC`，`IS_INLINE = 1` | +1（换算公式扣除） |
| `WR_ELEMENT_FOOTNOTE(note)` | `Footnotes[]`，`text_offset` 为插入点，注释文本写入 StringPool | 0（旁路锚点） |
| `alt` | StringPool，`Images[].alt_*` | — |
| `width` / `height` / `class_name` 提示 | 忽略（不可信；尺寸只用 `wr_image_probe_size()` 的探测结果） | — |

**限制**：libweread 目前不产出加粗、斜体、引用、代码块、对齐等事件，所以从 `.wrz` 展开的 `.ikc` **只有 `HEADING` 一种 Span**。如需更丰富的样式，需要另行扩展 libweread 的元素类型（独立任务，不阻塞阶段 A）。

其他字段：
- `IKC1.chapter_uid` = WeRead `chapter_uid`（libweread 中为 `int32_t` 且 `>= 0`，可无损放入 `u32`）；
- `IKC1.text_codec` 默认 `IKB_CODEC_RAW`（免去板端 LZ4 压缩开销，开章零拷贝）；
- 插图走 **JPEG/PNG 直通**（`pixel_fmt = IKB_PIX_JPEG | IKB_PIX_PNG`、`codec = IKB_CODEC_RAW`），用 `wr_image_probe_size()` 从 JPEG SOF / PNG IHDR 探测尺寸，写入 `enc_w`/`enc_h`/`orig_w`/`orig_h`。

### 2.4 插图来源与缺图修复

- 图片**不在 `.wrz` 内**：`.wrz` 保存时，趁 catalog tar URL 仍有效，把章节引用的外部图片预热到账号级 `cache/img/`（见 `weread_offline.h`）。展开时用 `wr_image_read(key)` 从缓存读取，并复制进 `.ikc`。
- **缺图**：如果展开时某张图的 key 为空或缓存未命中，写入 `pixel_fmt = NONE` + `SOURCE_MISSING`（保留 `alt`），并在 IKC1 头部置 `HAS_MISSING_IMAGES`（design.md §4.2 / §4.3）。
- **补图**：打开置了 `HAS_MISSING_IMAGES` 的章节时，若网络可用，后台尝试重新获取图片（必要时刷新 tar URL）。图片补齐后，从保留的 `.wrz` 重新展开 `<uid>.ikc`，并按 design.md §6.3 原子替换。
- **空间**：同一张图会同时存在于 `cache/img/` 和 `.ikc` 中。按 D1，`cache/img/` 不主动删除，由 LRU 淘汰；`.ikc` 中已有副本的图片可以优先淘汰。`.wrc` / `.wrt` 在对应 `.ikc` 生成成功后删除。

### 2.5 旧缓存迁移

`.wrz` 在 `caa2658` 才引入，在此之前离线下载的章节只有 `.wrc`（以及 `.wrt`）。迁移规则：

- **`.wrc` → `.ikc`**：打开章节时（或后台空闲时批量）调用 `wr_offline_read_chapter(..., on_element)` 取元素流，按 §2.3 同一映射生成 `.ikc`；图片用 `wr_offline_read_image()` 从 `.wrc` 内读取。成功后删除 `.wrc` / `.wrt`。
- **只有 `.wrt` 的章节**：`.wrt` 已丢失插图和结构，**不做转换**。过渡期保留旧的 `.wrt` 阅读路径，联网时重新拉取 `.wrz` 展开。
- 旧阅读路径（`.wrc` / `.wrt`）至少保留一个固件版本，待迁移完成后移除。

### 2.6 代码位置（D2）

`libweread` 计划通过 `WR_WITH_IKB` 提供可选格式模块 `src/ikc/wr_ikc.c`。以下签名仅说明数据层职责。

```c
/* 由 .wrz 离线展开为 .ikc（TEXT_VERBATIM，JPEG/PNG 直通，缺图置 SOURCE_MISSING） */
wr_err_t wr_raw_chapter_unpack_to_ikc(wr_client_t *client, const wr_book_t *book, int32_t uid);
/* 由旧 .wrc 离线迁移为 .ikc */
wr_err_t wr_offline_wrc_to_ikc(wr_client_t *client, const wr_book_t *book, int32_t uid);
```

- ESP-IDF：`idf_component.yml` 增加对 inkbook 组件的依赖，并用 Kconfig 开关控制；
- POSIX：CMake 通过 `add_subdirectory` 或 `FetchContent` 引入 inkbook，`tests/` 增加展开与迁移用例；
- `WR_WITH_IKB` 关闭时，libweread 保持现有 `.wrc` 行为，不引入任何 inkbook 符号。

### 2.7 FatFS 适配器与开机恢复

`eink-firmware` 通过 `ibreader` 的 PAL 对接板级资源。

1. **带互斥锁的 `ikb_io_t` FatFS 适配器**：把 `f_lseek + f_read` 封装为原子的 `read_at`，满足 `libikb` 无状态并发切片访问的契约（design.md §7.1）；
2. **PSRAM 分配器 `ikb_alloc_t`**：`alloc` 映射到 `heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)`；`ikb_limits_t` 建议 `max_text_bytes = 512 KiB`、`max_image_raw_bytes = 2 MiB`、`max_spans = 65536`；
3. **原子发布与开机恢复**：`.ikc` / `.ikb` 按 design.md §6.3 的 `.tmp` + `.bak` 流程发布。**开机恢复只扫描 `*.ikc`、`*.ikb` 及其 `.tmp` / `.bak`**。libweread 现有的 `commit_tmp_file(..., keep_bak)` 会把 `.bak` 作为有意保留的上一版备份（如进度 `.wrp.bak`、`.wrt.bak`），这些文件不得被 inkbook 的恢复规则删除。

---

## 3. 已缓存章节合并为 `book.ikb`

用户在 `weread-app` 离线管理面板发起合并，由 `libweread` 的可选格式模块调用 `libikb` 生成 `book.ikb`。

- **章节结构对齐**：`.ikb` 的 `chapter_count` 必须等于 `toc.jsonl` 中的章节数，章节下标 `index = chapter_idx - 1`（WeRead `chapter_idx` 从 1 开始）。TOC 条目由 catalog 的层级生成。
- **元数据**：`ikb_merge_begin()` 写入 `IKB_META_TITLE`、`IKB_META_AUTHOR`、`IKB_META_BOOK_ID`（WeRead `bookId`）、`IKB_META_SOURCE_VER`（WeRead `version`）。
- **封面**：来自 `covers/<cover_key>.<ext>`，通常是 JPEG。可以直通写入（书架显示时需要宿主解码器），也可以在合并时用固件解码器转成 `I4` 封面，书架即可直接调用 `ikb_decode_cover()`。建议后者。
- **章节**：按目录顺序遍历。`<uid>.ikc` 存在时调用 `ikb_merge_add_ikc()`（4 KiB 恒定缓冲纯字节拷贝，零转码）；未下载或需购买的章节调用 `ikb_merge_add_missing(uid, 0)` 写入缺章占位，保证 TOC 下标与全书章节结构不漂移。
- **导出范围（D3）**：`book.ikb` 默认只写入账号缓存目录。只有全部章节都未加密的书，或用户自传书（`CB_*`），才允许导出到用户可见目录。

---

## 4. WeRead 云端 UTF-16 进度同步

WeRead 服务端通过 `POST /book/read` 同步章内阅读位置，`chapter_offset` 以 **UTF-16 码元**计（已核对 `weread.h` 中的 `wr_progress_update_t`）。

`weread-app` 从阅读事件提取书籍、版本、章节 UID 和章内 UTF-8 字节偏移，交给 `libweread` 处理偏移换算、离线队列和云端同步。恢复时按相反方向换算，再由适配器构造 `rd_position_t`。页码随字体和版式变化，不用于跨设备定位。

1. **写入规则**：从 `.wrz` 或 `.wrc` 展开 `.ikc` 时必须置 `TEXT_VERBATIM`，并严格遵守 §2.3 的映射。除插入的 `U+FFFC` 外，所有映射都保持 UTF-16 长度不变。
2. **偏移换算**：本地 UTF-8 字节位置 `p` 换算为相对 libweread 纯文本流的 UTF-16 偏移（design.md §4.5）：

   $$\text{weread\_utf16}(p) = \text{utf16}(p) - \left|\{\, i : \text{Images}[i].\text{text\_offset} < p \,\}\right|$$

   脚注是旁路锚点，不向 `Text` 注入 `[注N]` 之类的字面串。
3. **M4 必须核对的口径**（服务端偏移是否以 libweread 纯文本流为基准）：
   - 段落之间的 `\n\n` 是否计为 2；
   - `<br>` 是否计为 1；
   - 插图是否计入；
   - 标题文字是否计入；
   - `li` 等单换行块是否计为 1。

   若服务端口径与 libweread 文本流不一致，应当修改 libweread 的纯文本生成规则，使其与服务端一致，而不是在 `.ikc` 中做非等长映射。

---

## 5. JPEG/PNG 直通解码与可选后台转码

### 5.1 宿主解码器注入

直通图的 `ikc_decode_image()` 返回 `IKB_ERR_UNSUPPORTED`，由 `libreader` 调度宿主注入的 `rd_image_decoder_t`（design.md §8.4）。固件侧实现 `decode`，复用现有的 JPEG/PNG → L8 解码与降采样能力（见 §8）。解码推迟到**实际翻到含图页时单张触发**，`rd_session` 的 2–4 张图片 LRU 兜底相邻翻页。

### 5.2 可选后台转码（JPEG/PNG → `I4`）

- **默认关闭**。先在 M4 实测单页按需解码的翻页延迟；如果配合后台预渲染已经做到翻页无感，就不需要额外的 SD 卡写入。
- **可选开关**：只在设备**充电且前台空闲**时，由低优先级任务把直通图解码、缩放到正文宽（如 `612 px`）、量化为 `I4 + LZ4_RAW`，生成新的 `.ikc` 并原子替换。单章自包含，可以随时中断。

---

## 6. 阶段 B & C：本地书库与微信读书共用 `ibreader`

### 6.1 阶段 B：本地书库原生支持 `.ikb`

- 本地书库扫描器识别 `.ikb` 扩展名，并且：
  - **忽略 `.ikc`**，避免把缓存碎片当成独立书籍；
  - **跳过账号缓存目录**（`<cache_dir>/<account>/`），否则 §3 合并出的 `book.ikb` 会和 WeRead 书架重复显示。
- 书架列表通过 `ikb_open()`（读 96 B 头）+ `ikb_read_meta()`（流式模式，零堆）+ `ikb_decode_cover()` 获取书名、作者与封面，共 3 次左右的 `read_at`，不读目录和正文。
- PC 端推荐用户用 `epub2ikb` / `txt2ikb` 预转换为 `.ikb`（插图预烘焙为 `I4 + LZ4_RAW`）后再传书。

### 6.2 阶段 C：统一排版与软光栅管线

1. `weread-app` 的 `rd_source_weread` 实现 `chapter_count`、`chapter_meta`、`open_chapter` 和 `close_chapter`。目录下标映射到章节 UID，缓存路径与格式选择由 `libweread` 管理。
2. 目标章节尚未就绪时，`open_chapter` 返回 `IKB_ERR_NOT_FOUND`。阅读会话保留原位置并显示占位页。Provider 收到缺章事件后协调后台任务，合并重复请求。读取或校验失败单独报告。
3. `libweread` 发布可读内容后，Provider 在 UI 线程核对文档实例和章节 UID。仅当前章触发重载。切书、关书或休眠前发起的过期任务不得刷新新会话。
4. 先用本地样本跑通书架、选书、翻页、保存和重开，再验收缺章补全与换书后的迟到通知。详见 [weread-app 阅读集成与验收](https://github.com/PseudoPower/weread-app/blob/main/docs/reader-integration.md)。

### 6.3 固件显示适配

- **字体**：把固件现有的内置点阵字库、SD 卡字库与 TTF 封装为 `rd_font_t` / `rd_face_t`，用 `rd_face_t::prewarm` 对接现有的 TTF 预热逻辑。
- **帧缓冲**：`rd_raster_page()` 直接输出 `I4`（`684×1216` 约 406 KiB）或 `I1`（约 102 KiB）帧缓冲给 EPD 驱动，并按 `rd_page_info_t.refresh_hint`（`RD_REFRESH_FAST` / `RD_REFRESH_GC16`）选择波形。

### 6.4 方案 B 复审与跨仓验收

首轮复审确认 `libweread` 与 `ibreader` 互不依赖，`rd_source_weread` 位于 `weread-app`。当时固件仍独立编排在线业务，现已迁移到通用 Provider。下表保留首轮验收口径，第二轮复核结果和分工见 §6.6。

| 优先级 | 问题 | 主责与配合 | 跨仓通过条件 |
|---|---|---|---|
| P0 | 登录与在线书架仅在固件走完整流程 | `weread-app` 主责，`eink-firmware` 接入 | 独立应用、动态插件和固件共用登录与书架流程。取消后无旧回调生效，在线刷新后断网仍可重开书架 |
| P1 | 网络请求持锁阻塞翻页 | `weread-app` 主责，`ibreader` 验证宿主 | 模拟请求保持未完成时，已缓存页能翻页、呈现并更新本地位置 |
| P1 | 首次云端续读后同步被阻塞 | `weread-app` 与 `libweread` | 从云端 UTF-16 偏移 600 翻到 610，远端未变可提交并确认。远端已变时不自动覆盖，用户可解决冲突 |
| P1 | 同书内迟到的补章结果抢回阅读位置 | `weread-app` 主责，`ibreader` 验证宿主 | 102 就绪前已翻到 103，则留在 103。仍等在 102 时恢复非零锚点 |
| P2 | 补章已落盘，休眠时通知丢失 | `weread-app` 主责，宿主与固件配合 | 重挂载成功后重新检查当前占位章，无需再次下载。旧通知不能改写新会话 |
| P2 | 整书目录重复扫描索引 | `libweread` 提供批量查询，`weread-app` 使用 | 仅有合并文件的千章样本一次目录刷新只扫描一遍整书索引，状态与单章查询一致 |
| P2 | SDK 默认构建依赖兄弟仓库 | `libweread` 主责，应用及固件显式启用 | SDK 默认在没有 `inkbook` 和 `ibreader` 时独立构建。启用格式支持只增加对 `libikb` 的依赖 |

各仓的复现步骤和验收清单见 [weread-app](https://github.com/PseudoPower/weread-app/blob/main/docs/reader-integration.md)、[libweread](https://github.com/PseudoPower/libweread/blob/main/docs/plan-b-acceptance.md)、[ibreader](https://github.com/PseudoPower/ibreader/blob/main/docs/architecture.md) 和 [eink-firmware](https://github.com/PseudoPower/eink-firmware/blob/main/docs/weread-provider.md)。

### 6.5 格式库的索引验收口径

本仓沿用 [`ikb_scan_index`](../libs/ikb/include/ikb/ikb_book.h) 和现有文件格式。账号隔离、缓存优先级与徽标计算分别由 SDK 和应用负责。测试只统计本次扫描落在索引区的 `read_at` 调用，区分文件头、章节元数据和实际开章所需的额外读取。

- [x] 用 1,000 条索引记录验证顺序扫描。每条 32 B，按当前 256 B 分批实现，共 125 次索引读取。回调顺序与文件顺序一致，包含缺章占位。若改动分块大小，按相同口径重算读取上限。
- [x] 分别注入索引 CRC 错误、CRC 正确但条目非法、读取中断，验证返回 `IKB_ERR_CRC`、`IKB_ERR_FORMAT` 和底层 I/O 错误。回调可能早于 CRC 校验结束，调用方只在整次扫描成功后发布结果。单条 UID 查询仍可独立使用。

### 6.6 第二轮复核与跨仓分工

复核基线为 `inkbook@1cce326`、`ibreader@f6c91c5`、`libweread@e9f6744`、`weread-app@ec06418`、`eink-firmware@67c94f2`。现已完成第二轮全部 6 项回归修复与 Provider **ABI V2** 升级，验收基线更新为：**`inkbook@f7d9246`、`libweread@e5a36f6`、`ibreader@30f5b51`、`weread-app@9640299`、`eink-firmware@891ca7c`**。桌面静态与动态 `dlopen` 入口三轮回归、独立产物 4 组合 ABI 矩阵（ASan+UBSan）、固件主机 PAL 故障注入（Test 5A–5F + 静态 ABI V2）及四个 ESP-IDF v6.1 固件配置洁净构建均已通过；470 / 397 真机行为保持 **待实机验证**。

按编号查阅 [宿主](https://github.com/PseudoPower/ibreader/blob/main/docs/architecture.md)、[协议与存储 SDK](https://github.com/PseudoPower/libweread/blob/main/docs/plan-b-acceptance.md)、[应用与插件](https://github.com/PseudoPower/weread-app/blob/main/docs/reader-integration.md) 和 [固件](https://github.com/PseudoPower/eink-firmware/blob/main/docs/weread-provider.md) 的具体用例与验收记录。

| 编号 | 复现入口 | 主责与改进建议 | 跨仓通过条件与当前状态 |
|---|---|---|---|
| P0-1 | 扫码确认请求阻塞时直接退出或卸载，跳过预先挂起 | `ibreader` 先通知取消再等待（`prepare_shutdown`），`weread-app` 使旧请求失效 | **桌面/插件/固件主机已通过**（迟到登录/书架请求=0、卸载无回调、重登仅 1 轮询链）；实机 **待实机验证** |
| P0-2 | 24 本分两批刷新，第二批返回 HTTP 200 空数组，重开只剩 20 本 | `weread-app` 按请求与响应 ID 集合位图验证完整性，再提交快照 | **桌面/插件/固件主机已通过**（空数组/缺项/重复顶替/错 ID 均保留旧 24 本，完整重试才更新）；实机 **待实机验证** |
| P1-1 | 甲书本地 610、远端 650，切至乙书后放行冲突并暂缓 | `weread-app` 隔离冲突对象与当前阅读会话并延迟异书冲突 | **桌面/插件/固件主机已通过**（乙书不变，甲书自动 POST=0 且稍后可解，切账号/版本旧操作失效）；实机 **待实机验证** |
| P1-2 | 102 展开落盘后、UI 轮询前重开，UTF-16 的 600 被当作本地字节位置 | `libweread` 以 `WRQ2` 区分待换算云端目标与本地字节位置，`weread-app` 重开时换算 | **SDK/桌面/插件/固件双屏主机已通过**（在线/离线均恢复含 1187 页，基线 600，已有导航不被覆盖）；实机 **待实机验证** |
| P1-3 | 重挂成功后拒绝一次偏移转换事务，再重试 | `weread-app` 保留待恢复目标，`ibreader` 返回 `ikb_err_t` 确认重载，固件注入存储失败 | **宿主/桌面/插件/固件主机已通过**（单次重试恢复原锚点，无重复下载或循环重载，未挂载零读卡）；实机 **待实机验证** |
| P2-1 | 损坏整书但保留独立 101、103，目录误报 0/7 | `libweread` 保留原批量失败并新增 `_batch_ex`，`weread-app` 按独立验证结果展示 | **格式库/SDK/桌面/插件/固件主机已通过**（7 章样本 2/7，换完好整书恢复 3/7，千章 125 次索引读预算不变）；实机 **待实机验证** |
| ABI | 比较 `ibr_host_t` 新旧定义，64 位复核环境中 64 B 增至 72 B，均为 V1 | `ibreader` 升级至 `IBR_PROVIDER_API_V2`（80 B host / 112 B provider）并 fail-closed 拒绝全部 V1，`weread-app` 同步 | **宿主（11/11）+ 应用（5/5）真实独立产物矩阵 ASan+UBSan 全通过**，固件三阅读器静态构建全通过 |

**本仓对 P2-1 的验证（`f7d9246` 已通过）**　已在 [格式测试](../tests/test_format.c) 新增 `test_standalone_ikc_unaffected_by_corrupt_ikb`，保留可独立打开的 `101.ikc` 与缺图 `103.ikc`，对 `book.ikb` 分别破坏文件头（魔数 / 头 CRC）、索引 CRC 或注入中途读错。独立文件的打开与正文加载结果在所有故障下完全不变；整书错误严格沿用 §6.5 返回值，校验结束前的回调结果不被发布为已验证切片。`-DIKB_SANITIZE=ON` 与 `OFF`（`-Wframe-larger-than=512`）下 6/6 CTest（`test_format` 9/9）全绿，未改动容器格式。

---

## 7. M4 实机验收与压测清单（Metalio 470 / ESP32-S31）

| 验收项 | 方法 | 通过标准 |
|---|---|---|
| **开章与翻页性能对比** | 同一本图文书（≥ 10 张插图）分别以 `.wrc`、直通 `.ikc`、预烘焙 `I4` 的 `.ikb` 测量 `read / img / layout / raster` 耗时 | `.ikc` 开章的 `img` 只含当前页（首页无图时为 0 ms）；预烘焙 `.ikb` 含图页的 `img` 耗时明显低于 JPEG 软件解码 |
| **实测数据回填** | 采集 15 KiB / 30 KiB 正文 LZ4 解压、120 KiB `I4` 图解压、`684×1216 I4` 光栅化及 FatFS 读取的真实耗时 | 用实测值替换 design.md §3.3、§8.4、§10.1 中的全部估算值 |
| **堆栈余量** | 记录任务 `stack_free`、`heap_internal` 与 `largest_psram` | 单章解析与排版无栈溢出，连续翻页 200 页无内存泄漏 |
| **云端进度核对** | 含标题、软换行、块级图、行内图、脚注、列表的真书，在 470 与手机微信读书之间双向同步 | §4 第 3 项的各项口径确认；UTF-16 偏移完全吻合 |
| **旧缓存迁移** | 用只含 `.wrc`、只含 `.wrt`、含 `.wrz` 三类旧缓存升级固件 | `.wrc` 章节离线可读并迁移为 `.ikc`；`.wrt` 章节仍可读；无章节丢失 |
| **缺图修复** | 断网展开含图章节，再联网打开 | 首次显示 `alt` 占位；联网后自动补图并原子替换 `.ikc`，`HAS_MISSING_IMAGES` 清除 |
| **删除清理** | 删除一本已合并 `book.ikb` 的书 | 版本目录内无 `book.ikb*` 残留；libweread 的进度 `.bak` 不受影响 |
| **掉电注入恢复** | 在 `.ikc` 写盘与 `.ikb` 合并的 `.tmp` / `.bak` 各阶段模拟断电重启 | 开机恢复后书库无半截文件，旧副本可回滚或完好的 `.tmp` 可正确发布；非 inkbook 的 `.bak` 原样保留 |

---

## 8. `eink-firmware` 迁移前核对记录

以下为原 `weread-firmware` 代码的核对记录，供迁移时对照。

- `main/business/weread/weread_reading.cc`：`ToClientOffset` / `ToLocalOffset` 已实现纯文本 UTF-16 换算（`\n` 计 1、图片不计入），注意现有 `NormalizeText()` 会把连续换行折叠为单 `\n`，因此 §4 第 3 项必须在 M4 用真书与服务端核对 `\n\n` 口径；
- `main/business/weread/weread_service.cc`：旧 `.wrc` 流程开章阶段 `DecodeChapterImages` 一次性解码最多 32 张图（`kMaxDecodedChapterImages = 32`）；
- `main/business/weread/weread_reading.cc`：旧 `RichCollector` 会向 `chapter.text` 拼接 `[注N]` 字面串；
- `main/infra/image/image_decode.h` 与 `progressive_jpeg.cc`：现有 `DecodeImageToL8(blob, blob_len, max_w, max_h, ...)` 已支持渐进式 JPEG 与降采样；
- `main/ui/apps/weread/weread_screen.cc`：`PreRenderWorker` 后台预渲染与 `WeReadPerf` 性能埋点可直接复用；
- `docs/weread-470.md`：内置 `25px`/`30px` 点阵字库、SD 卡 `fonts/*.ef` 与 `fonts_ttf/*.ttf` 均已就绪。

---

## 9. 评论下载与位置换算

评论缓存使用 [`.ikt` 格式](companion-formats.md#8-评论缓存-iktkind-3)，由“微信读书”应用下载，v1 只读。`.ikt` 与 `<uid>.ikc` 同目录、同主名，TXT 格式书为 `<uid>t.ikt`。章节并入 `book.ikb` 后，`.ikt` 仍留在原处。删除书籍缓存时一并删除。

> **已用真实账号核对（2027-01-02，一本 EPUB 格式书）**　三个接口都能用，结果见 §9.3。最初的字段说明来自第三方资料（[接口说明](https://github.com/zhaohongxuan/obsidian-weread-plugin/blob/HEAD/docs/weread-agent-api.md)、[端点清单](https://github.com/teng-lin/weread-omni/blob/HEAD/docs/endpoints.md)、[range 说明](https://github.com/huangtingrun/Koreader-weidu/blob/HEAD/weread.koplugin/docs/weread-annotations-flow.md)）。

### 9.1 按需下载

| 时机 | 接口 | 写入 |
|---|---|---|
| 进入一章 | `/book/underlines`，整章一次 | 章节记录和划线处。跳过人数为 `0` 的条目 |
| 点开划线处 | `/book/readreviews`，每个 `range` 每次最多 20 条 | 想法 |
| 点开一条想法 | `/review/single` | 回复 |

书籍标识取 `weread:<bookId>:<version>`，不含账号，因此同一设备上的账号共用该书的划线笔记。划线笔记写入 `cartos/user/`，v1 不与微信读书云端同步。

### 9.2 `range` 换算

`range`（如 `389-528`）计的是**章节原始 HTML 的 Unicode 字符数，包含标签，从 0 开始，不含开头的 BOM**。它不同于 `.ikc` 的 UTF-8 偏移，也不同于 §4 云端进度的 UTF-16 偏移，**禁止**直接套用。

1. 将该章所有 `range` 的端点排序，顺序解开保留的 `.wrz`（D1）。用与 §2.3 相同的映射走一遍 HTML，把各端点换成 `Text` 的 UTF-8 偏移。
2. 端点落在标签或字符实体内部时，起点后移、终点前移到最近的正文字符。范围内没有正文时，`place` 写 `0`。
3. 成功的写 `place = 1`，并保留原始 `range`，供请求想法时使用。
4. 下载想法后，用引用的原文核对。一致则写 `place = 2`；不一致则在本章查找，唯一命中时改正，否则写 `0`。引用的原文可能被服务器截短或拼接，比较时忽略空白，并允许只匹配开头。
5. 没有 `.wrz` 的旧章节不显示评论，重新下载该章后再换算。

### 9.3 实现前的核对

用一章真实的 EPUB 格式书和一章 TXT 格式书确认：

- [x] `libweread` 现有的登录凭证可以调用这三个接口。
- [x] EPUB 格式书的 `range`：抽查一章的 6 处划线，换算出的位置与引文吻合。每条想法有自己的 `range`，可能比所在划线长或短几个字，只有两者相同时才能用它的引文核对划线。
- [ ] `range` 计数的其余口径：BOM、补充平面字符、`\r\n`，以及 TXT 格式书的基准文本。
- [x] `/review/single` 的回复在顶层 `comments`，总数在 `commentsCount`。`commentsDirection=0` 从旧到新，`1` 从新到旧；`commentsMaxIdx` 是回复的序号。响应不说明是否还有下一页，要用已取条数和总数判断。
- [ ] 连续请求是否触发限流，以及需要的间隔。
