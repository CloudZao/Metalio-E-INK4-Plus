# SD 存储与数据管理

**中文** | [English](sd-storage.md)

[开发规范](#sd-卡文件存储开发规范) · [路径清单](#路径清单) · [挂载与清理](#挂载与清理) · [系统配置与阅读摘要](#系统配置与阅读摘要) · [恢复出厂设置](#恢复出厂设置)

固件将 SD 卡挂载到 `/sdcard`，产品根目录为 `/sdcard/metalio/e-ink/`。电脑打开 SD 卡时从 `metalio/e-ink/` 进入，不要再创建一层 `sdcard/`。下文路径均相对产品根目录，卡根目录的升级包单独列出。

## SD 卡文件存储开发规范

### 按数据用途选择目录

- 用户直接导入或管理的文件放入已有资源目录，如 `books/`、`wallpaper/`。内部索引、状态和缓存分开存放。只有已有目录无法表达独立用途时才新增产品一级目录。
- 先判断设置能否纳入现有配置镜像。需要跨重启保留、独立读写和重置的单份设置可放在 `settings/`，例如 `settings/bluetooth_audio_devices.json`。按书籍、应用或会话分组的记录使用专属子目录。系统服务数据归入 `settings/system/`。
- 可重建缓存、会话文件和工作文件放入 `temp/<feature>/`，按需区分 `cache/` 与 `work/`。每个模块只清理自己能识别且已停止使用的文件。**不要递归清空 `temp/`**，其中可能仍有待恢复的原图或未完成的安装。
- ELF 应用通过宿主接口管理私有状态和业务文件。安装目录、状态目录和下载目录各有独立的清理规则，详见[应用商店](app-store.md)和 [ELF 应用开发说明](../tools/elf_app/README_zn.md)。

### 新增或调整路径

1. **定义路径。** 在 [sd_paths.h](../main/infra/storage/sd_paths.h) 复用或定义公共路径宏，从 `SD_APP_ROOT` 或已有父目录派生，业务代码不硬编码挂载点。界面展示用 `SdUserPath()`。动态文件名和相对路径由所属模块统一生成。
2. **登记目录。** 固定目录及其父目录登记在 [sd_layout.cc](../main/infra/storage/sd_layout.cc) 的 `kSdDirectories`，由 `SdEnsureAppLayout()` 准备。写入前用 `SdEnsureDirectory()` 检查已登记目录。按书名、号码或应用生成的子目录先校验名称，再从已准备的父目录逐级调用 `SdEnsureDir()`。不要把文件名或动态目录加入登记表。
3. **校验输入。** 对外部相对路径使用 `SdIsValidRelativePath()`，逐段用 `SdIsValidFileName()` 校验 FAT 名称，并限制在业务根目录内。用户文件名含扩展名最多 246 个 UTF-8 字节。AP 网页路径上限为 511 字节，不含挂载点。预留分隔符、暂存后缀和终止符，检查拼接结果。生成显示名时可用 `SdUtf8PrefixLength()`，不要截断外部路径后继续访问。
4. **保护写入。** 在现有后台任务中执行读写。用 [SdAccessTransaction](../main/boards/common/storage/sd_access.h) 覆盖完整操作，并由业务层串行处理同一目标。绑定原卡的异步任务用 `SdAccessMountGeneration()` 检查介质变化。无卡、USB 占用、换卡和读取失败时保留已有数据，仅确认文件不存在时才按首次创建处理。已有配置镜像的重试和恢复策略见下文。
5. **选择提交方式。** 有界 JSON 文件可用 [ReadJsonFile() 和 WriteJsonFile()](../main/infra/storage/json_file.h)。整块数据使用 [WriteFileAtomic()](../main/infra/storage/file_write.h)。已刷盘并关闭的临时文件用 [SdCommitFile()](../main/infra/storage/sd_file_commit.h) 提交。检查返回值，失败时保留恢复所需的副本。FAT 不保证断电或多文件提交的原子性。
6. **补齐清理与验证。** 明确创建、覆盖、移动、删除、卸载和恢复出厂设置时的处理。涉及旧路径时验证迁移和失败恢复，确认新记录可读后再删除旧记录。检查无卡、空间不足、写入中断和换卡场景。日志只记录操作、阶段和错误码，避免输出凭据、号码、设备地址、用户路径和内容。同步维护本清单的中英文版本。

例如，`SD_PATH_BT_AUDIO_DEVICES` 从 `SD_PATH_SETTINGS` 派生，完整路径为 `/sdcard/metalio/e-ink/settings/bluetooth_audio_devices.json`。父目录已登记，无需新增目录。

书籍辅助数据、分页工作文件和壁纸名称分别使用 [sd_data_layout.h](../main/infra/storage/sd_data_layout.h) 中的 `SdDataBookPath()`、`SdDataBookWorkPath()` 和 `SdDataWallpaperMetaPath()`，避免手工拼接路径而遗漏旧记录。图像解码和壁纸保存使用 [SdCreateWorkFile()](../main/infra/storage/sd_work_file.h) 创建独占工作文件。调用方须持有 SD 事务，负责关闭文件描述符并删除工作文件。

## 路径清单

`<hash>` 是相对书库或壁纸目录的路径按 SHA-256 计算得到的小写十六进制值，`<prefix>` 取首个字符。`<hex8>` 表示八位十六进制值。`<installedName>` 是安装时确定的目录名，`<appId>` 是应用标识。将尖括号及其中的名称替换为实际值。

### 用户资源和安装文件

| 路径 | 内容 | 生命周期与清理 |
|:---|:---|:---|
| `books/` | 书籍正文，可按类别建子目录。 | 删除正文与清理阅读记录分开处理。 |
| `wallpaper/` | 用户壁纸、待机图与关机图。 | 缺少有效关机图时使用固件内置的 `bg_shutdown.a2i1`，无需在卡上创建同名文件。 |
| `fonts/` | 阅读字体 `.ef`，缺字扩展包 `extended-fonts.fontpack`。 | 默认和备用阅读字体分别为 `misans_40_2.ef`、`font_misans_regular_25_2.ef`。 |
| `fonts_ttf/` | 系统和阅读使用的 `.ttf`、`.otf` 源字体。 | 转换后的阅读字体放入 `fonts/`，保留源文件。 |
| `fonts_ime/zh-CN/` | 拼音词库 `pinyin-dictionary.bin` 和随附许可。 | 下载时在目标旁写入 `.tmp`，校验后再替换词库。 |
| `apps/<installedName>/` | 安装清单 `manifest.json`、程序 `<installedName>.elf` 和应用可访问的业务子目录。 | 由商店安装和恢复。卸载不会递归删除用户添加的业务子目录。 |
| `文件上传前必读说明.txt`、`Read_Before_Upload.txt` | 产品根目录的中英文上传说明。 | 397 和 397 Lite 启动挂载成功后补齐缺失文件，保留已有文件。 |

### 设置、个人数据和诊断文件

| 路径 | 内容 | 生命周期与清理 |
|:---|:---|:---|
| `settings/sys_config.json`、`settings/reader_data.json` | 系统配置和阅读摘要的 SD 镜像。 | 分别与 NVS 同步。恢复出厂设置时按字段重置，保留其他设备记录。 |
| `settings/wificonfig.json` | Wi-Fi 网络及凭据。 | 独立同步，存在待写回标记时以 NVS 为准。不要随日志分享。 |
| `settings/key_bindings.json` | 按键绑定。 | 恢复出厂设置时清除，按键恢复默认绑定。 |
| `settings/bluetooth_audio_devices.json` | 蓝牙发送模式最近连接的耳机和音箱，最多 16 组名称及地址。 | 读取失败不覆盖。恢复出厂设置时清除卡内记录。 |
| `settings/books/<filename>/<hash>/` | `reading.pos` 保存进度和时长，`bookmarks.bmk` 保存书签，`metadata.json` 保存书籍 UUID、相对路径和内容指纹。 | 文件夹名包含书籍扩展名。删除正文或恢复出厂设置均保留逐本记录。 |
| `settings/books/<filename>/<hash>-<bookKey>/` | 同一路径的书籍内容指纹改变时，旧记录归档到此目录。`<bookKey>` 为旧书的 UUID。 | 保留旧进度和书签，不与新书混用。 |
| `settings/apps/<installedName>--<appId>/` | 应用私有状态 `<key>.bin` 和宿主录音 `recording.wav`。 | 更新和恢复出厂设置时保留。卸载时清理私有文件、备份和待提交副本。 |
| `settings/system/device/<MAC>/` | 国内版机主头像和昵称，按设备隔离。 | 仅进入用户信息页时尝试联网同步。恢复出厂时清除当前卡上的本机资料，未插入的卡上旧资料失效。 |
| `settings/system/telephony/` | 通讯录 `contacts.json` 和通话记录 `call_log.json`。 | 恢复出厂设置时清除这两个文件及其暂存和备份。 |
| `settings/system/telephony/RingtoneMusic/` | 用户提供的来电铃声 `.mp3`。 | 恢复出厂设置时重置选项，保留铃声文件。 |
| `settings/system/sms/<number>/messages.json` | 按对方号码保存短信会话。目录名中的 `*` 编码为 `%2A`。 | 删除会话时清理对应文件。恢复出厂设置时清理短信目录内容。 |
| `settings/system/logs/` | 运行日志 `metalio_logs.txt` 和导出的崩溃转储 `metalio_coredump.elf`。 | 转储替换可产生 `.tmp`、`.previous`。恢复出厂设置时清理，分享前检查敏感信息。 |

### 缓存、会话和工作文件

| 路径 | 内容 | 生命周期与清理 |
|:---|:---|:---|
| `temp/books/cache/<prefix>/` | 以 `<hash>` 为基名，封面 `.a2l8`、`.a2i1`，TXT 索引 `.idx`，书籍结构索引 `.rsi`。 | 可重建。清理逻辑也识别旧 `.cpg` 文件。 |
| `temp/books/work/` | 分页工作文件 `rpages-<id>.tmp` 和偏移索引 `rpages-<id>.tmp.idx`。 | 阅读会话释放时清理，启动首次挂载时清理匹配的残留文件。 |
| `temp/bwchat/messages/`、`temp/bwchat/images/` | 百问会话 `mNNNNN.json` 和 A2UI 图片 `<hex8>.bin`，写入中使用同基名的 `.tmp`。 | 仅当前启动周期使用，初始化时清理。无卡不落盘，恢复出厂设置时清除。 |
| `temp/image/` | 渐进式 JPEG 解码工作文件 `pj-<hex8>.tmp`。 | 首次使用前清理匹配的旧文件。清理失败时暂缓创建。 |
| `temp/wallpaper/work/` | 壁纸保存工作文件 `ws-<hex8>.tmp`。 | 保存或删除前清理。首次挂载也清理旧解码器的 `pj-` 残留。 |
| `temp/wallpaper/work/backup/<filename>` | 覆盖保存前的原图。 | 首次挂载时，目标缺失则还原，目标存在则清理备份。恢复前可能是唯一原图。 |
| `temp/wallpaper/meta/<prefix>/<hash>.json` | 壁纸显示名称。 | 丢失后回退到文件名。通过设备删除壁纸时一并清理。 |
| `temp/app_store/<installedName>--<appId>/` | 安装下载 `download.part`、断点 `download.part.json`、待提交清单 `manifest.json.part`、私有写入 `data-<key>.bin.part` 和 `recording.wav.part`。 | 由商店和宿主管理。清除断点会丢失续传进度，不要在下载或提交期间清理。 |

### 目标文件旁的暂存与备份

下列文件由写入模块管理。名称相似的文件可能处在不同的提交阶段，清理时要核对正式文件、备份和正在执行的任务。

| 操作 | 文件及恢复用途 |
|:---|:---|
| 设置与记录 | `WriteFileAtomic()` 使用 `.tmp` 和 `.backup`。Wi-Fi 配置使用 `.tmp` 和 `.bak`。系统配置和阅读摘要的 `.invalid` 保留损坏内容。 |
| 阅读记录 | 旧版 `.pos` 和 `.bmk` 迁移使用 `.migrate` 和 `.migration-backup`。读取和清理还会识别部分旧 `.previous`、`.tmp.previous` 文件。 |
| 网页上传 | 在目标目录创建 `.cz-<filename>.part`，覆盖时用 `.cz-<filename>.bak` 保护原文件。`.cz-` 是保留前缀。 |
| 资源下载与字体转换 | 云端资源下载可使用 `.tmp`。`SdCommitFile()` 未指定备份路径时使用 `.cloud-backup`。字体转换在输出文件旁使用 `.bmp.tmp`、`.tmp` 和 `.bak`。 |
| 应用安装与文件写入 | 续传记录在下载目录中使用 `download.part.json.part` 和 `download.part.json.cloud-backup`。安装目录中的 `manifest.json.cloud-backup` 和 `<sha256>.elf` 用于恢复旧版本。应用文件接口在目标子目录使用 `.xz-write.part`、`.xz-download.part`，保留 `.xz-` 前缀和 `.cloud-backup` 后缀。 |

### 卡根目录的升级包

主控本地升级读取 `Metalio-E-Ink4-Plus.bin`，蓝牙芯片升级读取 `BH1098-dongle-ota.bin`。两个文件直接放在卡根目录，与 `metalio/` 同级。使用前核对目标板型和芯片。升级成功后相应模块尝试删除升级包，取消主控升级会保留文件。

## 挂载与清理

**挂载与恢复。** [SdCardManager](../main/boards/common/storage/SdCardManager.cc) 在每次启动后的首次挂载调用 [SdDataPrepare()](../main/infra/storage/sd_data_layout.cc)，补齐目录、清理分页工作文件并恢复壁纸备份。后续挂载补齐目录，不扫描或迁移书库。已有 `ui/` 和 `recordings/` 保持原样，不默认创建录音目录。旧会话缓存和日志不自动搬迁。补齐上传说明时会尝试删除卡根目录的 `README_UPLOAD.txt` 和产品根目录的 `上传前必读说明.txt`。

**阅读与壁纸。** 打开书籍前先等待该书待写进度完成。升级后首次打开时按路径查找旧记录，迁移成功并验证后再清理旧文件。失败时保留旧记录供下次恢复。进度快照包含北京时间单日阅读时长和最后一次有效阅读结算时间。旧进度和时长仍可恢复，缺少确切日期口径的数据不计入同步的北京时间当日时长。书籍缓存和壁纸元数据兼容旧的无分层目录及旁路文件。壁纸名称仍可从旧 `.meta.json`、`.meta` 读取。

**删除与移动。** 书架、设备文件管理和网页文件管理共用 `business/transfer/sd_files` 的删除遍历，书架保留仅限书库子路径、递归深度上限及取消规则。删除书籍时清理正文、关联封面、索引和最近阅读入口，保留进度、时长、书签及设备历史累计时长。正在打开或阅读的书籍无法删除，已排队的进度仍会保存。同名其他格式书籍仍存在时，保留共用的旧封面。单书删除按已知路径清理，带未知会话编号的旧分页工作文件随所属目录清理。递归删除目录时先处理书籍，再清理旁路文件。

网页文件管理将同名书籍移到另一目录时会迁移其阅读记录并沿用 UUID，目标位置已有阅读记录时需先选择其他目录。通过 U 盘移到新路径或更改书名时，设备按新书处理。删除壁纸同时清理名称元数据、保存备份和对应启用设置。

**USB 访问。** 将 SD 卡导出为 USB 磁盘前，停止设备侧文件操作。电脑端写入后请安全弹出。直接在电脑上删除文件不会触发设备的关联清理。

## 系统配置与阅读摘要

`settings/sys_config.json` 和 `settings/reader_data.json` 与本机 NVS 双份保存。新文件保留 `version: 1` 标记，读取不按版本号拒绝文件；重复字段与重复 MAC 记录按首个匹配项处理。启动时先挂载 SD 并导入配置，再初始化网络、时钟、充电参数及显示和阅读偏好。有效 JSON 优先于 NVS；文件不存在时从 NVS 创建，缺失的旧配置使用默认值。迁移只读取已登记的 NVS 字段，不扫描书库，也不移动 `.pos`、`.bmk`。

系统配置的 `shared` 保存主题、系统字体、音量、振动、前光、阅读排版与操作、听书开关及偏好、书架、电源、网络、翻页器、壁纸、时区、日志、忽略版本和商店地址覆盖项。字段登记和校验见 [user_config.cc](../main/sysmgmt/storage/user_config.cc)。Wi-Fi 凭据和按键绑定继续由原有独立文件管理。

`boards` 按固件板型标识分组。397、397 Lite 和 470 的国内版与国际版各有独立记录。系统语言（`ui/language`）、开机引导状态（`ui/setup_done`）、对话云服务（`chat_cloud/provider`）和网易本地播报开关（`chat_cloud/yx_tts`）保存在当前板型下。本机 NVS 也按国内版和国际版分开保存这些设置，无卡启动时只读取当前版本的偏好。开机引导状态默认为 `-1`（未完成），在最后一页选择「开始使用」后写入 `0`（已完成）。

当前板型缺少上述字段时，先从当前版本的 NVS 补齐。没有有效记录时，国内版默认中文和百问 AI，国际版默认英文和网易 AI，网易本地播报默认开启。旧的通用 NVS 值和 `shared` 中的同名偏好不导入。同步时清理所有 `shared` 下的这三个旧字段，包括重复分组中的同名字段，保留其他设置。

397 和 397 Lite 的充电参数为 `charge/ichg_ma`，470 为 `charger/current_ma`，同板型共享；`devices` 数组通过 `board/mac_address` 匹配设备，其 `screen` 保存边缘偏移和默认偏移，470 另保存刷新配置、页面效果和黑色深度。470 的设备节点还保存 `battery/gauge`，默认值 `-1` 表示待探测和配置，`0` 表示 BQ27220，`1` 表示 CX2271。手动将本机的 `battery/gauge` 设为 `-1` 并重启，可重新探测并配置电量计。BQ27220 配置版本、FCC 初始化标记和 UUID 仅保存在本机 NVS。缺少板型或本机记录时从本机 NVS 补齐；已有但类型错误的分组不会被自动替换。共享的 `network/hardware` 直接沿用保存值，需要重新检测时手动改为 `-1` 并重启。

阅读摘要保存 `reader` 下的 `rec0`–`rec3`、`hs_sec`、`hs_fin`、`hs_ok`、`hs_days`，以及 `reader_boot/book`；时长摘要保持字符串，每日统计保持原编码。最近阅读路径沿用 AP 传输的路径容量，按扣除书库目录前缀后的可用字节数保存，不另设更短上限。逐本阅读位置、时长和书签仍使用原辅助文件，不合并到 JSON。

无卡或介质暂不可用时，设置继续保存到 NVS。NVS 层只登记已成功写入的字段，并在提交成功后发出轻量通知；字段通知不分配内存，也不改变 NVS 提交结果。运行期 JSON 同步复用现有 `TaskDomain::Storage`：当前已在该任务中则顺序执行，其他任务合并投递。写卡失败保留待重试字段，与 Wi-Fi 共用原有存储重试入口，不新增任务或应答队列。启动导入在配置缓存初始化前同步完成；导入按命名空间复用 NVS 句柄，原值比较交给 SDK。通用文件保存复用 `WriteFileAtomic()` 和现有 SD 访问事务，执行刷盘、暂存及备份替换。

介质重新挂载后，已有有效 JSON 优先于本机尚未同步的修改；除补齐缺项和清理废弃字段外，写回只覆盖明确修改的字段，保留其他板卡、设备和未知字段。通过电脑编辑配置后应安全弹出并重启，使硬件和已缓存的界面偏好完整生效。

字段类型、范围、枚举或组合错误时使用默认值并同步 NVS，JSON 原字段保持不变，日志按文件汇总警告。整体语法损坏时尝试恢复 `.backup` 或完整的 `.tmp`；没有可用恢复文件时，将坏文件保留为 `.invalid`，重建该文件的默认配置并同步对应 NVS，不清空其他命名空间。读取失败或内存、栈余量不足不会触发默认重建。两个文件分别提交，不保证跨文件原子性。

配置文件大小、同步字段登记数量，以及忽略版本、商店地址和每日统计字符串不另设固定容量；字段继续遵循原有业务范围、NVS 和文件系统的能力。解析前分别估算内部 RAM 短字符串和 PSRAM 节点、文本及打印缓冲，并检查递归所需的任务栈余量，沿用 cJSON 的原有解析边界。只有存在待导入或待写回数据时才检查预算；预算不足时保留 NVS 和原文件，延后同步。RTC 格式标记、旧配网标记、账号凭据、云端连接参数和工厂测试状态不纳入这两个文件。

## 恢复出厂设置

在“设置 → 测试 → 系统操作”选择“恢复出厂设置”。确认后恢复共享配置、当前板型和本机 MAC 对应的已登记参数，重置来电铃声和振动，清除天气缓存、老化测试续跑标记、Wi-Fi 网络及密码、BLE 翻页器配对和按键学习记录。设备还会清除 WorkBuddy 授权、待授权会话和两种对话服务的本地连接配置。重启时在网络和翻页器初始化前再次清理本机数据，防止关机前的后台写入恢复旧状态。恢复出厂会将共享的开机引导状态重置为 `-1`，下次正常开机再次进入引导。设备 UUID 和屏幕 VCOM 校准保留。本机清理不会解除服务器上的设备绑定。

恢复出厂设置将 470 的本机 `battery/gauge` 重置为 `-1`。重启后，后台任务清除 BQ27220 配置版本和 FCC 初始化标记，再按[电量计配置策略](battery-soc-and-charge.md)重新探测和配置。397 固定使用 BQ27220，恢复出厂时直接清除这两个标记。

仅对确认时已挂载的 SD 卡清除独立 Wi-Fi 和按键配置、蓝牙音频设备记录、通讯录、通话记录、短信、聊天记录和图片缓存、运行日志和导出的崩溃文件。按键恢复初始绑定，手势和拒接后保持唤醒恢复开启。保留铃声文件、电子书、字体、壁纸、已安装应用及其私有数据。最近阅读、开机续读、累计时长、读完数量和每日统计清零，逐本进度、时长、书签与元数据保留，仍可参与阅读同步。

取消不修改数据。USB 占用或确认后介质切换时请重试。无卡时先清理本机，系统配置、阅读摘要及空 Wi-Fi 列表在存储可用后写回。即使换卡，待同步的空列表也会覆盖新卡上的 Wi-Fi 配置。按键、通讯等个人文件不会延后删除。两份配置文件分别提交，保留其他板型、其他设备的专属记录及未知字段。

有卡时先清理卡上的个人文件，包括相关暂存和备份文件。此步骤失败时，后台同步不会继续清除本机授权和配对。进入本机恢复阶段后，如果操作中断，下次开机会重试本机清理。已删除的数据无法回滚，请检查原卡后重新执行恢复。
