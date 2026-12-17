# 电池检测与电量显示策略

本文描述 470 与 397 的 **电量计显示** 与 **充电芯片控制** 的分工与策略。470 自动识别 BQ27220 或 CX2271；397 保留 BQ27220。二者独立：电量计只观测与显示；是否真充、何时停充由充电 IC 硬件 + 驱动策略决定。

| 模块 | 芯片 | 代码 | 职责 |
|------|------|------|------|
| 电量计 | BQ27220 / CX2271（470） | `main/boards/common/power/battery_gauge/battery_gauge.{h,cc}` | 电压/电流采样、SOC 显示、UI 充电标志 |
| 充电 IC | CX25601N | `main/boards/common/power/cx25601n/cx25601n.{h,cc}` | VREG/ICHG/ITERM、EN_CHG/EN_TERM、再充 kick、欠压 BATFET |
| 板级接入 | — | `charger_control.cc` | I2C1 + 总线锁上挂两芯片；默认 ICHG 1000mA |
| 状态栏 | — | `Board::GetBatteryLevel()` | 电量图标 / 闪电图标（UI 就绪后接） |

---

## 1. 角色分工（物理 vs 软件）

```text
USB 5V ──► CX25601N ──► 电池（BAT）
              │              │
              │              └── 电量计测电压/电流
              └── 软件写寄存器：VREG / ICHG / EN_CHG / EN_TERM …
```

| 问题 | 谁决定 |
|------|--------|
| 电池支路有没有充电电流 | **物理**（充电 IC + 通路）；电量计只读 mA |
| 何时停充（充满终止） | **充电 IC 硬件**（CV + ITERM 等）；软件可改阈值 / 关 EN_TERM |
| UI 显示几%、是否闪电图标 | **软件**（`GetBatteryLevel()`） |
| USB 表总电流 vs 表计电流 | 不是一路：USB 表含整机耗电；电量计只看电池支路 |

**结论：** 不能靠改电量计参数「设成在充 / 设成满」。改充电行为要动 CX25601N 寄存器与再充逻辑。

---

### 电量计识别与采样

`BatteryGauge` 在绑定总线后识别电量计，采样与初始化共用互斥锁。优先探测旧 BQ27220，仅在明确无应答时尝试板级启用的 CX2271；总线错误不作为型号切换依据。CX2271 必须通过版本和状态检查后才能写入唤醒命令。唤醒遵循 V0.0.11 的四步顺序：`0x90=0x00`、`0x91=0x55`、`0x08=0x26`、`0x08=0x06`。Active（`0x08`）或厂家确认可正常计量的 Sleep（`0x10`）均允许继续采样，不反复唤醒；Shutdown（`0x02`）仍须重新初始化。就绪还须通过电压范围校验，后续电量显示必须成功读出电流。未就绪时每十秒最多重试一次，采样异常时不使用失败返回值更新显示。

CX2271 的电压结果按 V0.0.11 的高字节在前、低 14 位有效格式换算，高两位保留，电流按有符号采样值和板级 `BOARD_CX2271_SENSE_MILLIOHM` 换算为毫安；BQ27220 保留原寄存器与小端读取方式。CX2271 只采集电压和电流，不写入电池参数。新硬件须核对电压、电流量程和充放电方向，并验证欠压保护与待机恢复。

### 计算方式与回退

397 和 470 的 `config.h` 默认设置 `BOARD_BATTERY_USE_CHIP_SOC=1`；Lite 默认设为 0，使用电压换算。识别到 BQ27220 时，`bq27220_soc.cc` 按 `BOARD_BATTERY_DESIGN_CAPACITY_MAH` 配置设计容量（397 为 1000 mAh，470 为 2000 mAh）。首次配置按出厂容量和初始化标记判断是否初始化满充容量 FCC，后续保留学习值。参数配置失败但采样正常时回退到电压换算。CX2271 使用电压换算。将开关设为 0 可强制使用软件算法，跳过 BQ27220 参数配置。未识别到电量计时没有有效电压来源，等待重新探测，不显示 0%。

芯片模式校验电池存在、计量状态、电压、SOC 和 FCC。首次有效采样、待机恢复及电量上升时直接同步，下降时每 30 秒最多降低 1 个百分点。无效采样不触发电量耗尽关机。两种模式共用有效显示电量为 0% 的关机判断和独立欠压保护。

电池测试页按实际算法显示数据。芯片模式显示芯片 SOC、设计容量、满充容量和剩余容量，软件模式显示电压换算的瞬时电量。两种模式均显示最终电量、电压、电流和充电状态。

## 2. 电压关键阈值

下表中的电量换算与满电确认阈值仅适用于软件模式。

| 名称 | 值 | 用途 |
|------|-----|------|
| 充电截止 VREG | **4400 mV** | CX25601N 恒压目标，硬件停充参考 |
| 显示满电 | `BOARD_BATTERY_FULL_MV` | 充电线性估算的 100%，同时用于满电确认 |
| 空电 | **3300 mV** | 充放电估算的 0% |
| 满电确认 | 达到板级满电电压并持续 **30 s** | 才允许目标/显示到 100% |
| 满电退出滞回 | `BOARD_BATTERY_FULL_EXIT_MV` | 已显示 100% 后，电压未跌破此值前保持 100% |
| 电流死区 | ±5 mA** | 判定充电 / 放电 / 空载 |

充电显示在空电电压与 `BOARD_BATTERY_FULL_MV` 之间线性估算；有效采样电压达到满电确认阈值并持续 30 s 后，允许按正常步进升至 100%。电压低于 `BOARD_BATTERY_FULL_EXIT_MV` 时退出满电显示。两项阈值在所选板型的 `config.h` 中成对维护，退出值必须低于确认值；充电 IC 的恒压目标仍为 4400 mV。

While charging, voltage maps linearly between the empty-battery voltage and `BOARD_BATTERY_FULL_MV`. Valid samples at or above the confirmation threshold for 30 s allow the display to reach 100% through normal steps. Full-display retention ends below `BOARD_BATTERY_FULL_EXIT_MV`. Both thresholds are maintained together in the selected board config.h; exit voltage must be lower than confirmation voltage. The charger IC's constant-voltage target remains 4400 mV.

---

## 3. 电量显示策略

入口：`BatteryGauge::GetBatteryLevel(level, charging, discharging)`。

系统监控任务约每秒采样并发布原子快照，监控日志仍约每三秒输出。`Board::GetBatteryLevel()` 和界面读取快照，不在 UI 锁内等待 I²C；采样失败或滤波重置时清除快照。

The system monitor samples approximately once per second and publishes an atomic snapshot; monitoring logs retain their approximately three-second interval. `Board::GetBatteryLevel()` and UI code read the snapshot without waiting for I²C while holding the UI lock. Failed samples and filter resets invalidate the snapshot.

### 软件电量换算

397 使用线性换算和 1% 步长，470 使用 5% 步长。下文以 470 为例，按电流方向选择电压估算曲线。开机或退出待机后等待 **3 s**，首次有效调用才读取显示所需的电压、电流并初始化电量；等待期间隐藏电量图标和百分比，并清除旧显示缓存，不用 0% 代替。底层采样仍供充电控制和欠压保护使用。

未充电时采用 424860-2000 测试表的工步 6：约 1000mA 放电至 3.3V，以实际放出容量 1870.7mAh 归一化为 0～100%，每 10% 提取电压点并分段线性插值。权威取点表维护在所选板型 `config.h` 的 `BOARD_BATTERY_DISCHARGE_MV`，电池测试页复用同一换算函数。该曲线对应本次测试的带载可用容量，不等同于静置开路曲线；不同负载、温度及电芯差异仍需整机校准。

充电时采用空电电压至板级满电确认电压的线性估算。测试表充电上限为 4.3V，而当前充电控制目标为 4.4V，不能直接据此建立完整充电百分比曲线；恒压尾充阶段仍由满电确认限制 100%。工步 2 的非满电放电和工步 8 的充至 4.0V 数据不参与本次映射。

### 3.1 流水线

```text
开机满 3s 后的瞬时电压、电流
    │
    ▼
未充电：实测放电曲线插值；充电：空电至板级满电电压线性估算
    │
    ▼
60 点滑动平均（同一曲线每秒最多采纳一个样本）→「目标电量」target
    │
    ├─ 未满 30s@满电确认电压：target 封顶 95
    ├─ 已显示 100% 且 mv≥满电退出电压：强制 target=100
    │
    ▼
向下量化至 5% 档位 → 单向步进 →「显示电量」（每 30s ±5%）
    │
    ▼
对外 level；charging = (电流>+5mA) && (level<100)
```

### 3.2 目标电量 vs 显示电量

| | 目标 target | 显示 displayed |
|--|-------------|----------------|
| 更新频率 | 同一曲线每秒最多一个滤波样本，各入口共享 | 每 **30 s** 最多变化 **5%**，始终为 5% 的整数倍 |
| 是否抖动 | 会（电压/滤波） | 不应来回抖 |
| 方向 | 无 | 充电中只升；未充电只降，满电确认完成时允许升至 100% |

首次有效电量向下量化到最近的 5% 档位，例如估算 53% 显示 50%。退出待机时同样先清除电量和滤波状态，等待唤醒负载稳定 3s 后重新采样，允许一次性跨多个档位校准，以反映待机期间充电或耗电；校准后重新开始 30s 步进计时。之后只有目标跨越档位，且步进间隔到期，才沿允许方向变化一档。首次满电确认完成前最高显示 95%。已确认满电的滞回状态跨待机保留，唤醒等待期间仍不显示电量；3s 后以新电压校验，未跌破满电退出阈值时可校准为 100%，跌破则清除满电状态并按曲线重新校准，避免无条件重置导致 100%→95%→100%。

### 3.3 插拔电与步进计时

充 / 放 / 空载方向变化（典型：插拔 USB）时，**重开 30 s 步进计时**。充电与非充电曲线切换时清除旧滤波样本，保留显示电量，避免两条曲线混合。显示计算和待机重置串行执行，避免监控、状态栏和阅读页并发修改共享状态。阅读页启用电量显示时每秒更新一次，以及时清除插拔充电后的旧标志。

避免：充电阶段计时已到期但「只许升」所以不动，一拔电立刻按「只许降」掉 5%，看起来像「拔电马上改电量」。

### 3.4 到 100% / 离开 100%

| 条件 | 行为 |
|------|------|
| 有效采样电压达到板级满电确认阈值并持续 **30 s** | 目标设为 100%，即使尾充终止、电流归零，也允许按正常步进升至 100% |
| 已显示 100%，且电压不低于板级满电退出阈值 | 保持 100%，不因满电确认阈值附近的电压波动掉到 95% |
| 电压跌破板级满电退出阈值且未在充（或步进允许降） | 可按 30 s 步进下降 |

电压/电流读取失败、电压超出有效范围，或相邻有效采样间隔超过 2s 时，重新开始满电确认，避免将未观测时段计入连续高电压时间。读取失败期间各电量显示入口清除百分比，不把默认零值显示为真实电量。

### 3.5 UI「充电」标志

| 内部 | 对外 `charging` |
|------|-----------------|
| `raw_charging = (电流 > +5 mA)`，用于单向步进方向 | `raw_charging && level < 100` |

**显示 100% 时即使芯片仍在 CV 尾充，也不报充电**（状态栏不显示闪电图标）。

### 3.6 电流读数含义

- 寄存器 `0x0C`，单位 mA，+ 充电 / − 放电。
- 测试页 `+0 mA` 为原始值（显示不做死区抹零）；「空载」判定用 ±5 mA。
- **不等于** USB 口总电流；系统从 VBUS 取电时，表计可为 0 而 USB 表仍有一百多 mA。

---

## 4. 充电控制策略（CX25601N）

### 4.1 默认硬件参数（`hw_init_defaults`）

| 项 | 典型值 | 说明 |
|----|--------|------|
| VREG | **4400 mV** | 固定截止，不做 IR 自适应抬压 |
| ITERM | **60 mA** | 尾电流低于此可终止（曾用 180 mA 易误停） |
| ICHG | init 500 mA；板级恢复设置中的 500/1000/1500，默认 1000 | 写 ICHG 时同步 IINDPM |
| DPDM | **关闭**自动识别 | 避免被判 SDP 限流 500 mA；`VBUS_STAT` 常为 0（显示「无输入」不可信） |
| EN_CHG | 上电打开 | 允许充电 |
| EN_TERM | REG0x14 **bit2** | 电流终止使能 |

充电设置提供 0.5A、1A、1.5A 三档，选择后立即应用并保存，重启后恢复。驱动按芯片 80mA 步进向下量化，实际 ICHG 分别为 480、960、1440mA；实际电池电流还受输入电源、负载及充电阶段影响。

### 4.2 后台任务（`charger_vreg_task`）

- **VREG 固定**为设定目标（默认 4400），不再随电流抬到 4450 等（曾导致 CC↔CV 软件抖）。
- `Vbat < VREG`：关 **EN_TERM**，避免未到截止就被 ITERM 停掉。
- `Vbat ≥ VREG`：开 EN_TERM，允许正常终止。
- 已终止（`CHG_STAT=NOT`）且电流≈0 且电压仍低于 VREG：`kick_recharge`（关 EN_TERM → toggle EN_CHG）强制再开一轮。
- 低于截止时约 **2 s** 巡检；否则约 **10 s**。
- **低电关机**：无 VBUS 时，VBAT≤3100mV 显示“当前电池电压过低，即将关机”；电量计有效显示电量为 0% 时显示“当前电量过低，即将关机”。两者同时满足时优先显示低电压提示。两种提示均在物理刷新成功后保留 3 秒，再写入 `REG0x18=0x01` 关闭 BATFET、切断电池供电。英文界面分别显示“Battery voltage critically low. Shutting down.”和“Battery critically low. Shutting down.”。提示不可用或刷新失败时仍执行保护断电；电量未就绪时不按 0% 处理。

低电提示绘制在按需创建的独立任务中执行，使用与显示任务相同的 16KiB 绘制栈，退出后释放。

### 4.3 充电状态含义（`CHG_STAT`）

| 值 | 文案 | 含义 |
|----|------|------|
| 0 | 未充电/已满 | 未在充或已终止（不一定真满） |
| 1 | 涓流/预充/CC | 含快充恒流 |
| 2 | 恒压降流 | CV |
| 3 | Top-off | 补电 |

硬件终止后，电压回落到仍高于再充阈值时，可能长时间 NOT；故有软件 kick。再充阈值（VRECHG）属芯片硬件回差，独立于电量显示的满电确认与退出阈值。

---

## 5. 常见现象对照

| 现象 | 解释 |
|------|------|
| USB 表有电流，表计 +0 mA，芯片「未充电/已满」 | 系统吃 VBUS；电池支路未充或已终止 |
| VBUS 显示「无输入」却在充 | DPDM 关闭导致 `VBUS_STAT` 误报；以电流/CHG_STAT 为准 |
| 插电电压冲高、拔电回落 | IR 压降；显示用单向步进 + 满电确认与退出滞回抑制抖 |
| 100% 仍有几十 mA、芯片 CV | 尾充正常；UI 已不显示充电图标 |
| 目标未跨越下一个 5% 档位 | 保持当前显示，直到目标跨档且步进计时到期 |

---

## 6. 调参入口（改策略时）

| 参数 | 位置 |
|------|------|
| 开机延迟、滤波长度、步进及满电计时 | `battery_gauge.h` / `.cc` |
| 满电确认/退出电压、显示步长及放电曲线 | 所选板型 `config.h` 的 `BOARD_BATTERY_*` |
| VREG 4400、ITERM、再充 kick、EN_TERM、欠压 BATFET | `cx25601n.cc` |
| 充电电流选项与默认值 | 所选板型 `config.h` 的 `BOARD_CHARGE_CURRENT_OPTIONS_MA` / `BOARD_CHARGE_CURRENT_DEFAULT_MA` |
| 状态栏闪电图标 | `GetBatteryLevel` 的 `charging` |

---

## 7. 相关文件

- `main/boards/common/power/battery_gauge/battery_gauge.h`
- `main/boards/common/power/battery_gauge/battery_gauge.cc`
- `main/boards/common/power/cx25601n/cx25601n.h`
- `main/boards/common/power/cx25601n/cx25601n.cc`
- `main/boards/common/bus/i2c/power_i2c.h`
- `main/boards/common/power/cx25601n/charger_control.cc`
- `main/boards/metalio-e-ink4-plus/metalio_e_ink4_plus_board.cc`
