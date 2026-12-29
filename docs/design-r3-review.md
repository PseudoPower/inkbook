# `design.md` 三轮设计评审意见（r3 → r4）与 WeRead 集成方案评审

| 项目 | 内容 |
|---|---|
| 评审对象 | [`docs/design.md`](design.md) 与 [`docs/integration-weread.md`](integration-weread.md)，提交 `63daa7f`（v1.0 草案 **r3**），以及二轮评审 [`design-r2-review.md`](design-r2-review.md) |
| 评审日期 | 2026-12-29 |
| 评审方法 | 逐条核对 r2 → r3 的 diff；集成方案中涉及 libweread 的说法，逐条对照 `libweread` 源码（`caa2658`）核对 |
| 处理结果 | 全部意见已在 **design.md r4** 与 **integration-weread.md** 新版中处理；三项需要负责人确认的决策按“建议默认”写入 integration-weread.md §0 |

---

## 0. 总评

**二轮评审质量较高**：它提出的 14 处问题基本都成立，其中包括 r2 留下的几处真实缺陷：
- LZ4 模式读入正文时漏了末尾 0 填充，`meta_text_crc32` 会校验失败；
- `text_raw_size` 允许为 0 与 `U+FFFC` 占位规则冲突；
- `ikb_read_meta` / `ikb_read_toc` 缺少分配器参数；
- `ikc_image_blob_cb` 没有跟着无状态 IO 一起改。

把 WeRead 专有内容拆到独立文档，也让主规范保持了中立。

但 r3 引入了两处新问题（R3-H1、R3-H2）。更重要的是，集成方案没有对照 libweread 的实际实现，存在多处会直接导致**进度偏移错误、缺图无法修复、旧缓存不可读**的缺口（R3-H3 ~ R3-H6）。

### 0.1 已对照 libweread 源码核对一致的说法

| 说法 | 依据 |
|---|---|
| v2 目录布局 `books/<book_dir>/v<version>/chapters/<uid/256>/<uid>[t].<ext>` | `include/weread/weread_store.h`、`wr_store_chapter_path()` |
| `.wrz` 保存时把图片预热到 `cache/img/` | `include/weread/weread_offline.h` 中 `wr_raw_chapter_*` 的注释 |
| `wr_image_probe_size()` 从 JPEG SOF / PNG IHDR 探测尺寸 | `include/weread/weread_reader.h`、`src/download/wr_image.c` |
| 云端进度 `chapter_offset` 以 UTF-16 码元计，经 `POST /book/read` 上报 | `include/weread/weread.h` 中的 `wr_progress_update_t`、`src/api/wr_book.c` |

### 0.2 无法核对的说法

涉及 `weread-firmware` 的说法，该仓库不在本次核对范围内：`weread_reading.cc` 已验证 UTF-16 换算、`DecodeImageToL8`、`PreRenderWorker`、旧流程开章最多解 32 张图、`RichCollector` 拼接 `[注1]`、`WeReadPerf`、25/30 px 点阵字库与 `.ef` 字库。已在 integration-weread.md §8 中标为“待核对”。

---

## 1. 问题清单总览

| ID | 严重度 | 范围 | 问题 | r4 处理 |
|---|---|---|---|---|
| R3-H1 | 🔴 高 | design §7.3 / §8.1 / §10.1 | `ikb_verify_index` 承诺零堆完成 UID 唯一性校验，只能 O(n²)；且每次开书都调用；栈预算自相矛盾 | 改为单遍 O(n)、不含 UID 校验；新增可选的 `ikb_verify_index_uids`；UID 唯一性明确为写端义务 |
| R3-H2 | 🔴 高 | design §4.5 | `TEXT_VERBATIM` 下的控制字符清洗不等长，进度公式失效；保留的零宽字符没有渲染规则 | 改为等长替换；新增默认可忽略码点零宽渲染规则 |
| R3-H3 | 🔴 高 | design §4.3 / §4.5，集成 §3 | libweread 文本流用 `\n\n` 分段、插图零宽；r3 的正文模型（单 `\n` 分段、块级图独段）迫使写端做非等长改动 | VERBATIM 下段落分隔保留原样、空段落零高度；块级图可以位于段中，读端强制拆分 |
| R3-H4 | 🔴 高 | 集成 §2 / §3 | 没有定义“源文本”和元素映射；没有说明 libweread 只产出标题这一种样式 | 新增映射表与限制说明 |
| R3-H5 | 🔴 高 | 集成 §2，design §4.2 / §4.3 | 图片不在 `.wrz` 内，展开时缺图会被永久固化；同一份图片多处存储 | 新增 `HAS_MISSING_IMAGES` / `SOURCE_MISSING` 与补图流程；明确存储策略（D1） |
| R3-H6 | 🔴 高 | 集成 §2.1 | 新查找顺序不含 `.wrc`，`caa2658` 之前的离线章节会变得不可读 | 新增 `.wrc → .ikc` 迁移，过渡期保留 `.wrt` 路径 |
| R3-M1 | 🟠 中 | 集成 §2 / §5 | `book.ikb` 生命周期：章节回退、删除时残留、书架重复 | 按章查找顺序、删除列表、扫描排除规则 |
| R3-M2 | 🟠 中 | design §6.3，集成 §2.2 | 开机恢复的“删除 `.bak`”会误删 libweread 有意保留的备份 | 恢复只处理 inkbook 文件 |
| R3-M3 | 🟠 中 | 集成 §2 | `.wrz → .ikc` 放进 libweread 会改变依赖方向，文档没有讨论 | 建议默认：可选模块 `WR_WITH_IKB`（D2） |
| R3-M4 | 🟠 中 | 集成 §2.3 | 支持把解密后的付费书导出到用户可见目录，有版权与服务条款风险 | 建议默认：加密书只留在缓存目录（D3） |
| R3-M5 | 🟠 中 | design §7.2 | `ikc_write` 的图片字段哪些由调用方声明、哪些由库统计不清楚 | 补充字段来源与写后校验 |
| R3-M6 | 🟠 中 | design §7.3 | `ikb_read_toc` 一次读入最多 2 MiB 的临时缓冲，在 MCU 上偏大 | 新增零堆两遍流式模式 |
| R3-L1 | 🟡 低 | design §5.2 / §5.4 | `cover_size >= 16` 与 `> 16` 两处不一致 | 统一为 `> 16` |
| R3-L2 | 🟡 低 | 集成 §2.3 | WeRead `chapter_idx` 从 1 开始，与 `.ikb` 下标的对齐规则缺失 | 明确 `chapter_count` 与下标映射 |
| R3-L3 | 🟡 低 | 集成 §2.1 | TXT 书命名（`<uid>t.*`）、`valid_ext`、缓存统计未覆盖 `.ikc` | 补充 wr_store 配套修改 |
| R3-L4 | 🟡 低 | 集成 §5.1 | WeRead 导出 `.ikb` 的封面是 JPEG；“单次 fseek”措辞不准确 | 合并时建议转 `I4` 封面；修正措辞 |
| R3-L5 | 🟡 低 | 集成全文 | 来自 weread-firmware 的说法未经核对 | 集中列为待核对项 |

---

## 2. 🔴 高优先级

### R3-H1 `ikb_verify_index` 承诺的零堆做不到

- **位置**：design r3 §7.3 `ikb_verify_index` 的注释、§8.1 `rd_source_from_ikb`、§10.1 预算表。
- **问题**：
  - r3 要求零堆流式校验“UID 唯一性”。不分配内存只能两两比较，复杂度为 O(n²)，并且要反复从 SD 卡重读索引。libweread 允许单书最多 16384 章（`WR_STORE_MAX_CHAPTERS`），最坏情况约 1.3 亿次比较；
  - `rd_source_from_ikb` 在初始化时调用它，因此**每次开书**都要付出这个代价；
  - §10.1 同一行写着“栈 < 256 B”和“0 B（4 KiB 栈/静态块）”，自相矛盾；如果用静态块，函数还会变得不可重入。
- **建议**：
  - `ikb_verify_index` 只做单遍 O(n) 校验：`index_crc32`、缺章约束、非缺章偏移递增，用 256 B 栈上读块；
  - UID 唯一性作为写端义务；
  - 另提供可选的 `ikb_verify_index_uids(r, scratch_alloc)`，分配 4n 字节排序后检查，供桌面工具使用；
  - `find_by_uid` 返回第一个匹配。
- **r4 处理**：采纳。

### R3-H2 `TEXT_VERBATIM` 的控制字符清洗不等长

- **位置**：design r3 §4.5 规则 7（二轮评审 R2-M2 的处理结果）。
- **问题**：
  - r3 允许 VERBATIM 写端执行 `\r\n → \n`，并“移除其余非法 C0/C1”。两者都会改变 UTF-16 长度，§4.5 规则 8 的进度换算公式会在没有任何提示的情况下失效；
  - VERBATIM 文本会保留 `U+200B`、`U+FEFF`、变体选择符等默认可忽略码点，但 libreader 没有规定如何处理它们；字体缺字形时会显示为方框。
- **建议**：
  - 清洗改为等长替换：`\r\n` 中的 `\r` → `U+200B`，独立 `\r` → `\n`，代码块外 `\t` → 空格，其余非法 C0/C1 → `U+200B`；
  - 新增规则：读端必须把默认可忽略码点按零宽处理（不测宽、不绘制、不显示缺字方框）。
- **r4 处理**：采纳。见 design §4.5 规则 7、规则 9，§8.3 (2) 第 9 条。

### R3-H3 libweread 文本流与 r3 正文模型不兼容（已核对源码）

- **位置**：design r3 §4.3 (3) 规则 2、§4.5 规则 1–2，集成方案 §3。
- **源码事实**（`src/reader/wr_xhtml.c`、`src/reader/wr_element.c`）：
  - `tag_newline_count()`：`p`、`div`、`blockquote`、`section`、`article`、`pre`、`h1..h6`、`hr` 请求 2 个换行，`br`、`li`、`tr`、`dt`、`dd` 请求 1 个换行；`request_newlines()` 对相邻请求取最大值；
  - `flush_pending_ws()` 只在后面还有文本时才写出 `\n` 或 `\n\n`，所以文本流开头和结尾都没有换行；
  - 插图通过 `wr_image_ref_t.text_offset` 定位，在文本流中**零宽**。
- **问题**：r3 要求段落之间用单个 `\n` 分隔（连续 `\n\n` 表示一个要渲染成空行的空段落），并且块级图必须独占一段。VERBATIM 写端要满足这两条，只能：
  - 把 `\n\n` 折叠成 `\n`：每个段落少 1 个码元；
  - 在块级图前后补 `\n`：多出码元。

  两种改动都不等长，进度换算公式失效，而且误差随段落数累积。
- **建议**：
  - VERBATIM 下段落分隔保留原样，`\n\n` 之间的空段落渲染为零高度，只起偏移占位作用；
  - VERBATIM 下块级图的 `U+FFFC` 可以出现在段落中间，读端在其前后强制拆分：前半段的末行不做两端对齐，后半段不缩进、不加 `para_gap`；
  - 这样 VERBATIM 的 `Text` = 源文本流 + `U+FFFC` + 等长替换，换算公式精确成立；
  - 服务端计数口径是否与 libweread 文本流一致，作为 M4 的核对项。
- **r4 处理**：采纳。见 design §4.3 (3) 规则 2、§4.5 规则 2 / 7 / 8，§8.3 (2) 第 1、8 条；集成方案 §2.3、§4。

### R3-H4 没有定义元素映射，也没有说明样式限制

- **位置**：集成方案 r3 §2.1、§3。
- **源码事实**：`wr_element_type_t` 只有段落开始/结束、文本、标题（带 `level`）、换行、块级图、行内图、脚注（`note`），**没有**加粗、斜体、引用、代码块、对齐。
- **问题**：集成方案没有说明 `.wrz` 展开后的 `.ikc` 能有哪些语义，读者可能以为能得到 EPUB 级别的富文本；“源文本”指什么也没有定义。
- **建议**：给出完整映射表，包括 `LINE_BREAK` 后的单个 `\n` → `U+2028`、与段落分隔合并时的处理、`width` / `height` 提示不可信应当忽略；并明确说明只有 `HEADING` 一种 Span，扩展样式是独立任务。
- **r4 处理**：采纳。见集成方案 §2.3。

### R3-H5 图片不在 `.wrz` 内，缺图会被永久固化

- **位置**：集成方案 r3 §2.1，design r3 §4.3 (3)。
- **源码事实**：`weread_offline.h` 说明 `.wrz` 只保存服务端原始章节响应，外部图片在保存时趁 catalog tar URL 仍有效，预热到账号级 `cache/img/`。
- **问题**：
  - 展开时如果图片缺失（tar URL 过期、缓存被淘汰、当时离线），r3 写入 `PIX_NONE`。但查找顺序里 `.ikc` 排在 `.wrz` 前面，这张图以后**再也不会被补上**；
  - 格式层面无法区分“有意无图”和“暂时缺图”；
  - 同一张图同时存在于 `cache/img/` 和 `.ikc` 中，再加上保留的 `.wrz`，没有任何空间策略。
- **建议**：
  - 新增 Images `flags` bit4 `SOURCE_MISSING`（只能与 `NONE` 同时出现）和 IKC1 `flags` bit5 `HAS_MISSING_IMAGES`（compat 位，Chapter Index 的镜像自动携带）；
  - 打开带该标志的章节时后台补图，补齐后从 `.wrz` 重新展开并原子替换；
  - 存储策略：保留 `.wrz` 作为重新展开的数据源，`cache/img/` 交给 LRU，`.wrc` / `.wrt` 在 `.ikc` 生成成功后删除。
- **r4 处理**：采纳。见 design §4.2、§4.3 (3) 规则 3，§8.3 (2) 第 8 条；集成方案 §0 D1、§2.4。

### R3-H6 旧缓存迁移断档

- **位置**：集成方案 r3 §2.1 的查找顺序。
- **问题**：
  - 新的查找顺序是 `book.ikb → book.epub → .ikc → .wrz → 联网`，**不含 `.wrc`**；
  - `.wrz` 由最近的 `caa2658` 才引入，在此之前离线下载的章节只有 `.wrc` / `.wrt`。固件升级后，这些章节离线就读不了了。
- **建议**：
  - libweread 已有 `wr_offline_read_chapter(..., on_element)` 和 `wr_offline_read_image()`，可以离线把 `.wrc` 转成 `.ikc`（使用同一套映射）；
  - 只有 `.wrt` 的章节已经丢失插图和结构，不转换，过渡期保留旧阅读路径，联网时重新拉取；
  - 旧路径至少保留一个固件版本。
- **r4 处理**：采纳。见集成方案 §2.2、§2.5。

---

## 3. 🟠 中优先级

### R3-M1 `book.ikb` 的生命周期没有定义

- **章节回退**：`book.ikb` 可能含有缺章占位，或者落后于之后新展开的 `.ikc`。r3 的查找顺序把 `book.ikb` 放在第一位，却没有说明遇到缺章时是否继续向下查找。
- **删除残留**：`wr_store_delete_book_cache()` 使用固定的删除列表，只有 `book.epub*` 和 `offline.*`，删书后 `book.ikb` 会残留。
- **书架重复**：本地书库扫描 `.ikb` 时，如果不排除账号缓存目录，同一本书会在书架上出现两次。
- **r4 处理**：
  - 改为按章查找：`.ikc` 优先，然后是 `book.ikb` 中的非缺章条目，缺章继续向下查找；
  - 删除列表加入 `book.ikb*`；
  - 扫描器跳过账号缓存目录；
  - 合并后已合并的 `.ikc` 可以删除。

  见集成方案 §2.1、§2.2、§6.1。

### R3-M2 开机恢复会误删 libweread 的备份

- **源码事实**：`wr_store.c` 中的 `commit_tmp_file(..., keep_bak)` 会把 `.bak` 作为**有意保留的上一版备份**（如进度 `.wrp.bak`，迁移代码里也有 `.wrt.bak`）。
- **问题**：design §6.3 规定“`<name>` 与 `<name>.bak` 同时存在时删除 `.bak`”。固件的开机恢复如果对整个缓存目录套用这条规则，就会删掉这些备份。
- **r4 处理**：design §6.3 新增“恢复范围（必须）”：只处理 `*.ikc`、`*.ikb` 及其 `.tmp` / `.bak`，其他模块的 `.bak` 原样保留。集成方案 §2.7 同步说明。

### R3-M3 依赖方向

- **问题**：如果像 r3 写的那样由“libweread 新增 `.wrz → .ikc` 路径”，libweread 就要依赖 inkbook `libs/ikb`，ESP-IDF 组件清单和 POSIX 构建与测试都要跟着改。文档没有讨论这一点。
- **r4 处理**：建议默认做成 libweread 内的可选模块 `src/ikc/wr_ikc.c`，由编译开关 `WR_WITH_IKB` 控制，关闭时行为不变；备选方案是放在固件侧做适配层。列为 D2，待确认。

### R3-M4 导出解密内容的风险

- **问题**：r3 §2.3 允许把合并出的 `book.ikb`“导出到 SD 卡可读目录”，相当于把解密后的付费书变成一个可以随意拷走的单文件，风险明显高于现在只留在缓存目录内的 `.wrc`。
- **r4 处理**：建议默认是加密书只留在账号缓存目录；只有全部章节都未加密的书或用户自传书允许导出。列为 D3，待确认。

### R3-M5 `ikc_write` 的图片字段来源不清楚

- **问题**：回调只拿到一个顺序写入口，但 `enc_w`、`codec`、`raw_size` 等字段从哪里来没有规定；选出最小压缩方式需要调用方先压缩一遍，这一点也没有写明。
- **r4 处理**：明确 `enc_w/enc_h/stride/pixel_fmt/codec/raw_size/flags/alt` 由调用方在 `ikc_build_meta_t` 中声明，`data_offset/data_size/data_crc32` 由库统计；写完后校验 `RAW` 时 `data_size == raw_size`、原生像素格式时 `raw_size == stride * enc_h`。

### R3-M6 `ikb_read_toc` 在 MCU 上内存偏大

- **问题**：r3 要求用临时缓冲一次读入整个 TOC 区（`max_toc_bytes` 默认 2 MiB）。一本 1 万多章的网文，TOC 区可以达到数百 KiB，对 MCU 偏大。
- **r4 处理**：`scratch_alloc == NULL` 时使用零堆两遍流式模式：第一遍用 256 B 栈上读块计算 CRC，第二遍逐条 `read_at` 回调；超长字符串在 UTF-8 边界截断并置 `truncated` 标志。`ikb_read_meta` 同样支持。

---

## 4. 🟡 低优先级

### R3-L1 Cover 长度下限不一致

- design r3 §5.2 写 `cover_size >= 16`，§5.4 写 `> 16`。
- **r4 处理**：统一为 `> 16`。

### R3-L2 章节下标对齐

- WeRead 的 `chapter_idx` 从 1 开始（`wr_progress_update_t` 注释），`.ikb` 的章节下标从 0 开始。
- **r4 处理**：集成方案 §3 明确 `chapter_count` 必须等于 `toc.jsonl` 的章节数，且 `index = chapter_idx - 1`。

### R3-L3 TXT 书命名与 wr_store 配套修改

- libweread 对 TXT 格式书的 `.wrc` / `.wrz` 使用 `<uid>t.<ext>` 命名；`valid_ext` 与本地缓存统计也没有覆盖 `.ikc`。
- **r4 处理**：`.ikc` 采用同一规则（`<uid>t.ikc`），`wr_store_chapter_path()` 的 `is_txt_ch` 判断加入 `ikc`；本地统计增加 `.ikc` 计数。

### R3-L4 封面格式与措辞

- 从 WeRead 合并出的 `.ikb`，封面来自 `covers/<key>.<ext>`，通常是 JPEG，不是 r3 §5.1 所说的“`I4` 封面”。
- “单次 `fseek` 获取书名、作者与封面”不准确：实际需要读头、读 Metadata、读 Cover，约 3 次 `read_at`。
- **r4 处理**：建议合并时把封面转成 `I4`；修正措辞。

### R3-L5 未核对的固件说法

- **r4 处理**：集中列入集成方案 §8，实施前逐项确认。
