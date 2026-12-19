# PocketAI 硬件电路图与焊接指南

本文档对应固件固定引脚定义 [`include/pins.h`](../include/pins.h)，所有 GPIO 与电源连接均已在 **ESP32-S3-N16R8** 实机验证通过。

> **重要提醒**：请勿随意更改 [`include/pins.h`](../include/pins.h) 中已验证的引脚映射，否则可能导致与 OPI PSRAM、QIO Flash 或 USB-Serial/JTAG 冲突。

---

## 1. 物料清单（BOM）

| 序号 | 器件名称 | 推荐规格 / 型号 | 数量 | 供电要求 | 备注 |
| --- | --- | --- | --- | --- | --- |
| 1 | 主控开发板 | ESP32-S3-N16R8（16 MB QIO Flash + 8 MB OPI PSRAM） | 1 | USB 5 V | 板载 3.3 V LDO 需能输出 ≥ 500 mA |
| 2 | 显示屏 | 1.54 寸 ST7789 IPS（240×240，SPI，8 针） | 1 | 3.3 V | 驱动频率 40 MHz（`SPI2_HOST`） |
| 3 | 数字麦克风 | INMP441 全向 MEMS I2S 麦克风模块 | 1 | 3.3 V | `L/R` 必须接 `GND`（左声道） |
| 4 | 数字功放 | MAX98357A I2S 3W Class-D 单声道功放模块 | 1 | 5 V | 接 5 V 避免欠压与破音 |
| 5 | 扬声器 | 4Ω 3W 或 8Ω 2W 腔体小喇叭 | 1 | 功放直驱 | 接 MAX98357A 输出端 `+` / `-` |
| 6 | 去耦电容（强烈推荐） | 100 µF ~ 470 µF / 10 V 电解电容 + 0.1 µF 陶瓷电容 | 各 1 | 并联在功放 5V-GND | 抑制大音量瞬态电流引起主控掉电重启 |
| 7 | 线材 | 28 AWG ~ 30 AWG 硅胶软线 | 若干 | — | 电源线尽量粗短，SPI 线尽量 ≤ 10 cm |

---

## 2. 系统连接拓扑图

```mermaid
flowchart LR
    subgraph PWR["供电网络"]
        V5["USB 5V 电源轨"]
        V3["板载 3V3 电源轨"]
        GND["公共地 GND"]
    end

    subgraph MCU["ESP32-S3-N16R8"]
        SPI["SPI2_HOST\nGPIO10 SCL\nGPIO9  SDA\nGPIO14 RST\nGPIO13 DC\nGPIO12 CS\nGPIO11 BL"]
        I2S0["I2S_NUM_0 (RX)\nGPIO15 WS\nGPIO16 SCK\nGPIO7  SD"]
        I2S1["I2S_NUM_1 (TX)\nGPIO4  LRC\nGPIO5  BCLK\nGPIO6  DIN"]
    end

    subgraph LCD["ST7789 240×240 IPS"]
        LCD_P["VCC / GND\nSCL / SDA / RST\nDC / CS / BL"]
    end

    subgraph MIC["INMP441 麦克风"]
        MIC_P["VDD / GND\nL/R → GND (左声道)\nWS / SCK / SD"]
    end

    subgraph AMP["MAX98357A 功放"]
        AMP_P["VIN / GND\n(并 100~470µF 去耦)\nGAIN 悬空=9dB\nSD 悬空=常开\nLRC / BCLK / DIN"]
    end

    SPK["扬声器\n4Ω 3W / 8Ω 2W"]

    V3 --> LCD_P
    V3 --> MIC_P
    V5 --> AMP_P
    GND --> LCD_P
    GND --> MIC_P
    GND --> AMP_P

    SPI --> LCD_P
    MIC_P --> I2S0
    I2S1 --> AMP_P
    AMP_P -- "OUT+ / OUT- (BTL 差分)" --> SPK
```

---

## 3. 逐引脚焊接电路图（ASCII 原理图）

```text
                             +---------------------------+
                             |     ESP32-S3-N16R8        |
                             |   (USB-C 5V 供电 / 烧录)   |
                             +---------------------------+
                               |   |   |               |
        =======================+   |   |               +=======================
        [供电与共地]                |   |                        [I2S_NUM_1 TX]
        5V  -----------------------+---|-----------------------+---> MAX98357A VIN
        3V3 -----------------------+---|---+---> ST7789 VCC    |        |
                                   |   |   +---> INMP441 VDD   |     [470uF] (电解电容 + 接5V, - 接GND)
        GND -----------------------+---+---+---> 全部模块 GND   |        |
                                       |   +---> INMP441 L/R   |       GND
                                       |                       |
   +-------------------------+         |                 +----------------------+
   |  ST7789 240x240 (SPI2)  |         |                 |   MAX98357A I2S 功放  |
   +-------------------------+         |                 +----------------------+
   | VCC  <---- 3V3          |         |                 | VIN   <---- 5V       |
   | GND  <---- GND          |         |                 | GND   <---- GND      |
   | SCL  <---- GPIO 10      |         |                 | SD    <---- 悬空     |
   | SDA  <---- GPIO 9       |         |                 | GAIN  <---- 悬空(9dB)|
   | RST  <---- GPIO 14      |         |                 | DIN   <---- GPIO 6   |
   | DC   <---- GPIO 13      |         |                 | BCLK  <---- GPIO 5   |
   | CS   <---- GPIO 12      |         |                 | LRC   <---- GPIO 4   |
   | BL   <---- GPIO 11      |         |                 | OUT+  ----> 喇叭 (+) |
   +-------------------------+         |                 | OUT-  ----> 喇叭 (-) |
                                       |                 +----------------------+
                                       |
                             +----------------------+
                             | INMP441 (I2S_NUM_0)  |
                             +----------------------+
                             | VDD  <---- 3V3       |
                             | GND  <---- GND       |
                             | L/R  <---- GND (左)  |
                             | WS   <---- GPIO 15   |
                             | SCK  <---- GPIO 16   |
                             | SD   ----> GPIO 7    |
                             +----------------------+
```

---

## 4. 引脚映射明细表

### 4.1 ST7789 1.54 寸显示屏（`SPI2_HOST`，40 MHz）

| ST7789 丝印 | ESP32-S3 引脚 | 方向 | 说明 |
| --- | --- | --- | --- |
| `VCC` | `3V3` | 电源 | **严禁接 5V**（除非你的屏幕板明确带 LDO 稳压芯片） |
| `GND` | `GND` | 地线 | 共地 |
| `SCL` / `SCK` | `GPIO 10` | MCU → LCD | SPI 时钟线（40 MHz） |
| `SDA` / `MOSI` | `GPIO 9` | MCU → LCD | SPI 数据输入 |
| `RST` / `RES` | `GPIO 14` | MCU → LCD | 硬件复位 |
| `DC` | `GPIO 13` | MCU → LCD | 数据 / 命令切换 |
| `CS` | `GPIO 12` | MCU → LCD | 片选（部分 7 针无 CS 屏可将此线悬空，但推荐 8 针带 CS 屏） |
| `BL` / `BLK` | `GPIO 11` | MCU → LCD | 背光 PWM 控制（高电平点亮） |

### 4.2 INMP441 数字麦克风（`I2S_NUM_0` RX，32-bit Mono Left）

| INMP441 丝印 | ESP32-S3 引脚 | 方向 | 说明 |
| --- | --- | --- | --- |
| `VDD` | `3V3` | 电源 | 仅支持 1.8 V ~ 3.3 V，**严禁接 5V** |
| `GND` | `GND` | 地线 | 共地 |
| `L/R` | `GND` | 电平选择 | **必须直接焊至 `GND`**，设为左声道以匹配固件 `I2S_STD_SLOT_LEFT` |
| `WS` | `GPIO 15` | MCU → MIC | I2S 字选择时钟（LRCLK，16 kHz） |
| `SCK` | `GPIO 16` | MCU → MIC | I2S 位时钟（BCLK） |
| `SD` | `GPIO 7` | MIC → MCU | 音频数据输出至 ESP32 DIN |

### 4.3 MAX98357A 数字功放（`I2S_NUM_1` TX，16-bit Mono Both）

| MAX98357A 丝印 | ESP32-S3 引脚 | 方向 | 说明 |
| --- | --- | --- | --- |
| `VIN` | `5V` | 电源 | 接开发板 `5V`（VBUS），保证 3W 驱动余量与避免 3.3V 稳压过载 |
| `GND` | `GND` | 地线 | 共地 |
| `LRC` | `GPIO 4` | MCU → AMP | I2S 左右声道时钟（WS） |
| `BCLK` | `GPIO 5` | MCU → AMP | I2S 位时钟 |
| `DIN` | `GPIO 6` | MCU → AMP | I2S 音频数据输入 |
| `GAIN` | 悬空（默认） | 增益配置 | 悬空 = **9 dB**（推荐）；接 `GND` = 12 dB；接 `VIN` = 6 dB；100 kΩ 接 `GND` = 15 dB；100 kΩ 接 `VIN` = 3 dB |
| `SD` | 悬空（默认） | 关断控制 | 悬空时内部上拉为默认左+右混音开启状态 |
| `OUT+` / `OUT-` | 喇叭两极 | BTL 差分输出 | **严禁将 `OUT-` 接到 `GND`**，否则会烧毁功放芯片 |

---

## 5. ESP32-S3-N16R8 禁占 / 慎用引脚提醒

如需二次扩展外设（按键、电池 ADC、舵机、传感器等），请务必避开以下引脚：

| GPIO 范围 | 占用原因 | 建议 |
| --- | --- | --- |
| `GPIO 26` ~ `GPIO 32` | 内部 QIO Flash 总线 | **严禁使用** |
| `GPIO 33` ~ `GPIO 37` | 8 MB **OPI PSRAM** 数据/时钟总线 | **严禁使用**（触碰会直接导致 PSRAM 初始化失败或崩溃） |
| `GPIO 19`、`GPIO 20` | 原生 USB-Serial/JTAG（`USB_D-` / `USB_D+`） | **严禁使用**，否则无法通过 USB 烧录与查看串口 |
| `GPIO 0`、`GPIO 3`、`GPIO 45`、`GPIO 46` | Strapping 启动配置引脚 | 尽量避免外接强上下拉器件，以免影响正常上电启动 |

---

## 6. 焊接工艺与抗干扰注意事项

1. **功放电源去耦（关键）**
   - MAX98357A 在播报高音量语音时瞬态电流可达 500 mA ~ 800 mA。强烈建议在 MAX98357A 的 `VIN` 与 `GND` 焊盘就近并联一颗 **100 µF ~ 470 µF 电解电容**（注意正负极！）和一颗 **0.1 µF 贴片/瓷片电容**，防止 USB 供电瞬间跌落触发 ESP32 欠压重启（Brownout）。
2. **麦克风与扬声器的物理隔离**
   - INMP441 麦克风与喇叭尽量布置在机身**相反两侧**或相隔 ≥ 4 cm，喇叭背面加装密封腔体、麦克风周围用海绵/硅胶套做声学减震，能大幅提高播报期间 **Barge-In（语音打断）** 的成功率并降低回声。
   - **INMP441 拾音孔方向**：注意模块拾音孔位置（常见模块拾音孔在金属壳背面 PCB 开孔处），焊接时切勿让胶水或助焊剂堵住拾音孔，也不要贴死外壳内壁。
3. **SPI 高速走线**
   - ST7789 工作在 40 MHz SPI 时钟，`SCL (GPIO 10)` 与 `SDA (GPIO 9)` 尽量保持短直（建议 ≤ 10 cm），避免与喇叭输出线（`OUT+ / OUT-` Class-D 高频 PWM 辐射）并行捆扎。
4. **地线布局（星型共地）**
   - 功放的大电流 `GND` 尽量单独走一根较粗短线直接回到开发板 `GND` 引脚，不要与 INMP441 麦克风的 `GND` 串联走同一根细线，避免功放回流电流串入麦克风形成底噪。

---

## 7. 通电前自检与上电验证清单

### 通电前（万用表蜂鸣档 / 电阻档）
- [ ] 测量 `5V` 与 `GND` 之间无短路。
- [ ] 测量 `3V3` 与 `GND` 之间无短路。
- [ ] 测量 `5V` 与 `3V3` 之间无短路。
- [ ] 确认 INMP441 `L/R` 已与 `GND` 导通，且 `VDD` 接在 `3V3`（非 `5V`）。
- [ ] 确认 MAX98357A `OUT+` / `OUT-` 均未与 `GND` 短路，电解电容极性未焊反。

### 上电后（115200 波特率串口日志检查）
正常启动应依次看到以下关键日志：
1. `PSRAM: ... / 8388608 bytes free` — 8 MB OPI PSRAM 正常。
2. `[AudioOutput] MAX98357A ready | 24000 Hz | vol=70%` — 功放 I2S1 正常。
3. `[TTS] Local ESP-TTS ready | voice=xiaole_20220719` — 离线小乐音库正常。
4. `[WakeEngine] Ready | WN1="你好小智" | WN2="Hi,ESP" | CN_MN=ON` — 麦克风 I2S0 与语音模型正常。
5. 屏幕亮起显示机器眼动画，且喇叭清晰播报开机欢迎语（或断网离线语音提示）。
