# CH32V307 SPI Flash Programmer

DIY USB SPI Flash 燒錄器，使用 **CH32V307VCT6** 自行開發韌體，連接電腦後可讀取、擦除、燒錄與驗證 SPI NOR Flash，並**自動辨識 1.8V / 3.3V 晶片**，自動切換供電與邏輯電平，避免把 1.8V 晶片接上 3.3V 燒壞。

> ⚠️ 狀態：設計概念階段。硬體、韌體與上位機協定都還在規劃與驗證中，尚未實測。接線與零件選型請在打板前對照 CH32V307 官方 datasheet / reference manual 再確認一次，尤其是 USB HS、SPI 與電源腳位。

## 設計概念

### 為什麼用 CH32V307VCT6

- QingKe V4F RISC-V 核心，最高 144 MHz，256 KB Flash / 64 KB SRAM，韌體空間足夠放晶片資料庫與 USB 協定。
- 內建 **USB 2.0 High-Speed PHY（480 Mbps）**，不用外加 PHY，燒錄大容量 Flash 時傳輸不會卡在 USB Full-Speed。
- 3 組 SPI，SPI1 可跑高速並配合 DMA，適合 Quad SPI 讀寫。
- LQFP-100 封裝，GPIO 充足，可以同時控制電源切換、電平轉換、電流監測與狀態 LED。
- 價格便宜、取得容易，適合 DIY 開源燒錄器。

### 系統架構

```text
電腦 (上位機軟體)
    │  USB Type-C
    ▼
CH32V307VCT6 ── USB HS (CDC / WinUSB Bulk)
    │
    ├─ SPI1 + DMA ──► 電平轉換器 ──► SPI Flash 插座 / 測試夾介面
    │                  (VCCA = Flash VCC, VCCB = 3.3V)
    ├─ GPIO ──► 可切換電源 (1.8V / 3.3V, 限流 + 電流監測) ──► Flash VCC
    ├─ ADC / I2C ──► 電流與電壓監測
    └─ GPIO ──► 狀態 LED、按鍵、蜂鳴器 (選配)
```

### 核心功能（規劃）

- USB 連接電腦，免驅動優先：第一版先做 USB CDC 虛擬串口，之後再評估 WinUSB Bulk 提升速度。
- 自動辨識 1.8V / 3.3V SPI Flash（見下方「自動辨識電壓」）。
- 讀取 JEDEC ID（`0x9F`）與 SFDP（`0x5A`），自動判斷容量、頁大小、擦除區塊大小。
- 支援 Read / Page Program / Sector Erase / Block Erase / Chip Erase / Verify。
- 支援 3-byte 與 4-byte 定址（>16 MB 晶片）。
- 支援 Standard SPI 與 **Quad SPI（第一版就做）**，使用兩顆 SN74AVC4T774PWR 處理 CS/CLK/IO0–IO3。
- 燒錄前自動備份、燒錄後自動驗證（CRC32 比對）。
- 過電流保護：電流異常立即斷電並回報上位機。

## 自動辨識 1.8V / 3.3V（最重要，也最危險的部分）

**原則：永遠先用低電壓試，絕對不要一上電就給 3.3V。** 1.8V 晶片接上 3.3V 供電或 3.3V 邏輯訊號都可能直接燒壞，而且外觀與腳位跟 3.3V 版本幾乎一模一樣（例如 Winbond W25Q128JV 是 3.3V、W25Q128FW 是 1.8V）。

規劃的辨識流程：

1. **預設斷電**：Flash VCC 關閉，電平轉換器 OE 拉低（Hi-Z），所有訊號不驅動。
2. **先給 1.8V**：開啟 1.8V 電源，限流約 50–100 mA，等待電源穩定。
3. **低速試讀**：SPI 降到約 1 MHz，讀 JEDEC ID（`0x9F`）與 SFDP（`0x5A`）。
   - 讀到有效 ID，且查表屬於 1.8V 家族 → 確認是 1.8V，保持供電，進入正常操作。
   - 讀到 `FF FF FF` 或 `00 00 00`（無回應）→ 可能是 3.3V 晶片在 1.8V 下無法工作，進下一步。
   - 電流異常（過流）→ 立即斷電，報錯，不再嘗試更高電壓。
4. **切換到 3.3V 再試**：先斷電並放電，確認 VCC 降到接近 0V 後，再切換 3.3V 供電，同樣限流、低速讀 JEDEC ID。
   - 讀到有效 ID → 確認是 3.3V 晶片。
   - 仍無回應 → 判定無晶片 / 接觸不良 / 晶片損壞，斷電並回報。
5. **鎖定電壓**：辨識完成後鎖定該電壓，整個燒錄過程不再切換；上位機顯示辨識結果與 JEDEC ID，讓使用者確認後才允許擦除/燒錄。
6. **手動覆寫**：上位機可強制指定 1.8V 或 3.3V（跳過自動辨識），但強制 3.3V 時要跳警告確認。

輔助判斷（查表用，不能單獨依賴）：

| 廠商 | 3.3V JEDEC ID 中間 byte | 1.8V JEDEC ID 中間 byte | 範例 |
|---|---|---|---|
| Winbond | `EF 40 xx` | `EF 60 xx` | W25Q128JV (3.3V) / W25Q128FW (1.8V) |
| Macronix | `C2 20 xx` | `C2 25 xx` | MX25L128 (3.3V) / MX25U128 (1.8V) |
| GigaDevice | `C8 40 xx` | `C8 60 xx` | GD25Q64 (3.3V) / GD25LQ64 (1.8V) |
| Micron | `20 BA xx` | `20 BB xx` | MT25QL128 (3.3V) / MT25QU128 (1.8V) |
| ISSI | `9D 60 xx` | `9D 70 xx` | IS25LP128 (3.3V) / IS25WP128 (1.8V) |

注意事項：

- 有些 3.3V 晶片在 1.8V 下可能「半工作」、回傳錯誤 ID，所以 ID 必須查表驗證，不能只看有沒有回應。
- 電平轉換器的低壓側電源（VCCA）必須跟著 Flash VCC 一起切換，否則邏輯電平還是錯的。
- **在線燒錄（ISP / 測試夾夾主機板上的晶片）風險更高**：燒錄器供電可能倒灌進主機板，喚醒其他晶片造成衝突。第一版建議先以「晶片拆下放插座」為主，在線燒錄列為進階功能，並在上位機加警告。

## BOM 表（初步選型，待確認）

| # | 零件 | 型號 / 規格 | 數量 | 用途 | 備註 |
|---|---|---|---|---|---|
| 1 | 主控 MCU | CH32V307VCT6 (LQFP-100) | 1 | USB、SPI、電源控制、韌體主體 | 青稞 V4F 144 MHz，內建 USB HS PHY |
| 2 | USB 連接器 | USB Type-C 母座 (16P) | 1 | 連接電腦、5V 供電 | CC 腳各接 5.1 kΩ 下拉 |
| 3 | MCU 電源 LDO | AMS1117-3.3 或 ME6211C33 | 1 | 5V → 3.3V 給 MCU | ME6211 壓差小、噪聲低，優先考慮 |
| 4 | Flash 可切換電源 | 雙 LDO + 負載開關，或可調 LDO | 1 組 | 輸出 1.8V / 3.3V 給 Flash | 見下方討論：雙 LDO 切換 vs DAC/數位電位器調壓 |
| 5 | 1.8V LDO | **XC6206P182MR（手上有）** | 1 | 1.8V Flash 供電 | SOT-23、1.8V、約 200–250 mA、無 EN 腳，必須配合負載開關控制通斷 |
| 6 | 3.3V LDO（Flash 用） | ME6211C33 | 1 | 3.3V Flash 供電 | 與 MCU 電源分開，避免互相干擾 |
| 7 | 負載開關 / 電源切換 | **TPS22918TDBVRQ1（手上有）** | 2 | 切換 1.8V / 3.3V 通路、斷電保護 | SOT-23-6、1–5.5V、2A、約 52 mΩ；QOD 快速放電正好用於電壓切換；需兩顆分別控制兩路電源 |
| 8 | 電平轉換器 | **SN74AVC4T774PWR（手上有 1 顆，需再找 1 顆）** | 2 | 3.3V MCU ↔ 1.8V/3.3V Flash 訊號轉換 | TSSOP-16、4 通道、每通道獨立 DIR；兩顆共 8 通道，處理 CS/CLK/IO0/IO1/IO2/IO3，剩餘通道備用 |
| 9 | 電流監測 | INA219 (I2C) 或取樣電阻 + ADC | 1 | 過流保護、辨識輔助 | INA219 精度好但成本高；取樣電阻便宜 |
| 10 | Flash 插座 | SOIC-8 寬體彈跳座 / SOP8 座 | 1 | 放拆下的 Flash 晶片 | 另預留 WSON-8 焊盤與測試夾排針 |
| 11 | 測試夾介面 | 2×4 排針 (2.54 mm) | 1 | 接 SOP8 測試夾線 | 線長建議 < 15 cm，訊號完整性 |
| 12 | 晶振 | 8 MHz 或 25 MHz 石英晶振 | 1 | MCU 主時鐘 / USB 時鐘來源 | 依官方範例電路確認頻率與負載電容 |
| 13 | USB ESD 保護 | USBLC6-2SC6 | 1 | USB D+/D- 靜電保護 | 靠近 Type-C 座放置 |
| 14 | 狀態 LED | 紅 / 綠 / 藍 LED + 1 kΩ 電阻 | 3 | 電源、忙碌、錯誤指示 | 或用一顆 RGB LED |
| 15 | 按鍵 | 輕觸開關 | 2 | BOOT / RESET、功能鍵 | BOOT0 需可切換進 ISP 下載模式 |
| 16 | 去耦電容 | 0.1 µF / 10 µF 陶瓷電容 | 多顆 | 每個電源腳就近去耦 | MCU 每組 VDD 一顆 0.1 µF |
| 17 | 上拉電阻 | 10 kΩ | 4–6 | CS、WP、HOLD 預設拉高 | 接到 Flash VCC 側（經電平轉換後） |
| 18 | 串聯電阻 | 22–33 Ω | 6 | SPI 訊號阻尼、減少振鈴 | 靠近驅動端放置 |
| 19 | 除錯介面 | 2-wire SDI 排針 (SWCLK/SWDIO) | 1 | WCH-Link 燒錄與除錯韌體 | 預留 PA13 / PA14 |


### 手上已有零件的設計調整

目前手上有三顆關鍵零件，設計直接以它們為準，不再用 TXS0108E：

- **SN74AVC4T774PWR**：4-bit 雙電源電平轉換，每通道獨立 DIR 控制，兩側電源都是 1.1–3.6V 可調。接法建議 **VCCA = MCU 側 3.3V、VCCB = Flash 側可切換電壓（1.8V/3.3V）**，因為 DIR / OE 控制腳的邏輯電平是參考 VCCA，這樣 MCU 的 3.3V GPIO 可以直接控制 DIR/OE，不會超壓。方向固定：CS、CLK、MOSI 為 MCU → Flash，MISO 為 Flash → MCU，正常 SPI 操作不需要切換方向，驅動能力也比 TXS0108E 的自動方向方案更適合高速與測試夾長線。限制是只有 4 通道：WP# / HOLD# 先在 Flash 側用 10 kΩ 上拉到 Flash VCC（不經轉換器），要支援 Quad SPI 的 IO2/IO3 需要再加一顆。
- **XC6206P182MR**：1.8V LDO，SOT-23，約 200–250 mA，**沒有 EN 腳**，所以不能靠它自己開關，必須在它的輸出後面串負載開關來控制 1.8V 通路。電流對裸晶片燒錄足夠（一般 Flash 燒錄/擦除約數十 mA），但在線燒錄夾主機板時可能不夠，這也是第一版先做插座式的原因之一。輸入端建議接 3.3V 而不是直接接 USB 5V，減少壓差發熱。
- **TPS22918TDBVRQ1**：負載開關，SOT-23-6，1–5.5V、2A、低導通電阻。需要**兩顆**（已確認手上有兩顆以上），一顆控制 1.8V 通路、一顆控制 3.3V 通路，韌體互鎖、先斷後通。它的 QOD（快速輸出放電）功能正好解決電壓切換時 Flash VCC 放電太慢的問題，CT 腳可調整上升時間、限制突入電流。注意它本身**沒有限流保護**，過流保護仍要靠電流監測 + 韌體快速關閉，或在電源路徑加保險絲/限流。

更新後的電源路徑：

```text
USB 5V ──► LDO 3.3V (MCU 用) ──► CH32V307、SN74AVC4T774 VCCA
              │
              ├─► XC6206P182MR (1.8V) ──► TPS22918 #1 ──┐
              └─► 3.3V (Flash 用，可與 MCU 同源或獨立 LDO) ──► TPS22918 #2 ──┴─► Flash VCC、SN74AVC4T774 VCCB
```



### Quad SPI 設計（第一版就做）

已決定第一版就支援 Quad SPI，再找第二顆 SN74AVC4T774PWR。通道分配：

| 轉換器 | 通道 | 訊號 | 方向 |
|---|---|---|---|
| U1 | A1/B1 | CS# | MCU → Flash（固定） |
| U1 | A2/B2 | CLK | MCU → Flash（固定） |
| U1 | A3/B3 | IO0 (DI) | 雙向，依階段切換 DIR |
| U1 | A4/B4 | IO1 (DO) | 雙向，依階段切換 DIR |
| U2 | A1/B1 | IO2 (WP#) | 雙向，依階段切換 DIR |
| U2 | A2/B2 | IO3 (HOLD#) | 雙向，依階段切換 DIR |
| U2 | A3/B3、A4/B4 | 備用 | 可留給第二顆 Flash 的 CS，或測試訊號 |

重要限制與韌體作法：

- **CH32V307 沒有硬體 QSPI 周邊**，只有標準 SPI。所以 Standard 模式用 SPI1 + DMA 跑高速，Quad 模式必須用 GPIO 軟體模擬（bit-bang）時鐘與四線資料。144 MHz 核心下 Quad 時鐘目標先抓 10–20 MHz，四線等效吞吐量仍可與 Standard 36 MHz 相當或更高，實際數字要實測。
- IO2 / IO3 建議接 PA0 / PA1，與 SPI1 的 PA4–PA7 同屬 GPIOA，bit-bang 時一次讀 GPIOA 輸入暫存器再拆位元。位元不連續會有拆解成本，若實測速度不夠，第二版 PCB 再考慮把六條訊號搬到同一埠連續位元。
- Quad 操作前必須先在 Standard 模式設定 Flash 的 QE（Quad Enable）位元，並處理 dummy cycles；不同廠商 QE 位置不同，靠晶片資料庫 / SFDP 判斷。
- DIR 切換時機：指令/位址階段 IO0–IO3 為輸出（MCU → Flash），讀取資料階段切為輸入（Flash → MCU），切換必須在 CLK 邊緣之間完成，避免匯流排衝突。OE 在斷電與辨識電壓期間拉低（Hi-Z）。
- 未設定 QE 前，IO2/IO3 是 WP# / HOLD#，必須保持高電平，韌體在 Standard 模式要主動驅動或上拉，不能浮接。


## 線路 / 接線規劃

### MCU 主要腳位分配（初步，待對照 datasheet 確認）

| 功能 | CH32V307 腳位 | 說明 |
|---|---|---|
| USB HS D- | PB6 (USBHS_DM) | 接 Type-C D-，經 ESD 保護 |
| USB HS D+ | PB7 (USBHS_DP) | 接 Type-C D+，經 ESD 保護 |
| SPI1 CS (NSS) | PA4 | 經電平轉換接 Flash CS# |
| SPI1 SCK | PA5 | 經電平轉換接 Flash CLK |
| SPI1 MISO | PA6 | 經電平轉換接 Flash DO (IO1) |
| SPI1 MOSI | PA7 | 經電平轉換接 Flash DI (IO0) |
| WP# 控制 | PB0（暫定） | 第一版不經轉換器，Flash 側上拉；Quad 版再控制 |
| HOLD# 控制 | PB1（暫定） | 第一版不經轉換器，Flash 側上拉；Quad 版再控制 |
| 電平轉換 OE | PB10（暫定） | 拉低 = Hi-Z，辨識/斷電時關閉 |
| 1.8V 電源 EN | PB11（暫定） | 控制 1.8V 通路 |
| 3.3V 電源 EN | PB12（暫定） | 控制 3.3V 通路，與 1.8V 互鎖 |
| 電流監測 I2C | PB8 / PB9（暫定） | 接 INA219 SCL/SDA，或改用 ADC 取樣 |
| 狀態 LED | PC0–PC2（暫定） | 電源 / 忙碌 / 錯誤 |
| 除錯 SDI | PA13 / PA14 | WCH-Link 2-wire 除錯 |
| BOOT0 | BOOT0 腳 | 按鍵或跳線切換 ISP 模式 |

### SPI Flash 插座接線（SOIC-8 標準腳位）

| Flash 腳位 | 名稱 | 接到 |
|---|---|---|
| 1 | CS# | 電平轉換器 A 側 ← PA4 |
| 2 | DO / IO1 | 電平轉換器 A 側 → PA6 |
| 3 | WP# / IO2 | 電平轉換器 A 側 ← PB0，10 kΩ 上拉至 Flash VCC |
| 4 | GND | 地 |
| 5 | DI / IO0 | 電平轉換器 A 側 ← PA7 |
| 6 | CLK | 電平轉換器 A 側 ← PA5 |
| 7 | HOLD# / IO3 | 電平轉換器 A 側 ← PB1，10 kΩ 上拉至 Flash VCC |
| 8 | VCC | 可切換電源輸出（1.8V / 3.3V），就近 0.1 µF + 10 µF 去耦 |

### 電源與電平轉換接法

```text
USB 5V ──┬─► LDO 3.3V (MCU 用) ──► CH32V307 VDD、電平轉換器 VCCB
         ├─► LDO 1.8V ──► 負載開關 A ──┐
         └─► LDO 3.3V (Flash 用) ──► 負載開關 B ──┴─► Flash VCC、電平轉換器 VCCA
                                                      │
                                              電流監測 (INA219 / 取樣電阻)
```

- 負載開關 A、B **互鎖**：韌體與硬體（或至少韌體）保證不會同時導通，切換時先全關、放電、再開另一路。
- 電平轉換器 VCCA 跟 Flash VCC 同步切換；VCCB 固定 3.3V。
- 辨識與斷電狀態下 OE 拉低，訊號 Hi-Z，避免 MCU 的 3.3V 訊號灌進未供電或 1.8V 的晶片。

## 韌體規劃

- **USB 層**：第一版 USB CDC 虛擬串口，自訂封包協定（同步頭 + 指令 + 長度 + 資料 + CRC16）；速度不夠再升級 WinUSB Bulk。
- **指令集**：辨識電壓、讀 JEDEC ID、讀 SFDP、讀取、頁燒錄、扇區/區塊/全片擦除、驗證、設定 SPI 速度、強制電壓、斷電。
- **SPI 層**：SPI1 + DMA 傳輸，辨識時 1 MHz，正常操作逐步拉高（目標 36 MHz 以上，依晶片與線長調整）。
- **電源管理**：電壓切換狀態機、過流即時斷電、切換放電等待、電壓鎖定。
- **晶片資料庫**：常見 Winbond / Macronix / GigaDevice / Micron / ISSI 型號的 ID、容量、電壓等級；未知晶片靠 SFDP 解析。

## 上位機規劃

- 跨平台優先（Windows / Linux / macOS），Python + PySide 或 Web Serial 網頁版二選一，待討論。
- 功能：自動辨識顯示、備份、燒錄、驗證、進度條、Log、強制電壓警告。

## 開發里程碑

1. 原理圖與 PCB 第一版（先求能通電、能除錯、能讀 ID）。
2. 韌體：USB CDC 通訊 + SPI 讀 JEDEC ID。
3. 電源切換與自動辨識 1.8V / 3.3V 實測（各找一顆已知晶片驗證）。
4. 讀取 / 擦除 / 燒錄 / 驗證完整流程。
5. 上位機軟體第一版。
6. Quad SPI 速度實測與優化、在線燒錄評估。

## 待討論的問題

1. **USB 協定**：先做 CDC 虛擬串口（簡單、免驅動），還是直接做 WinUSB Bulk（快、但上位機要寫驅動綁定）？我傾向 CDC 先行、協定預留升級空間。
2. **電源方案**：雙 LDO + 負載開關切換（簡單可靠），還是單顆可調 LDO + DAC 調壓（可支援 2.5V 等其他電壓、但複雜）？第一版我傾向雙 LDO。
3. **電平轉換器 / Quad SPI**：已決定第一版就做 Quad SPI，用兩顆 SN74AVC4T774PWR（手上 1 顆、再找 1 顆）。待實測：CH32V307 無硬體 QSPI，GPIO bit-bang Quad 的實際速度。
4. **Quad SPI**：第一版就支援，還是先 Standard SPI 求穩定、硬體預留 IO2/IO3？
5. **插座形式**：SOIC-8 彈跳座、WSON-8、測試夾排針，哪些要上板？板子尺寸有沒有限制？
6. **在線燒錄**：要不要支援測試夾夾主機板？這會影響電源設計（防倒灌）與上位機警告流程。
7. **上位機形式**：Python 桌面程式，還是 Web Serial 網頁版（免安裝、但瀏覽器有限制）？
8. **電流監測精度**：INA219（準、貴一點）還是取樣電阻 + MCU ADC（便宜、要校準）？

## 授權

待定（傾向開源，MIT 或 GPL，待討論）。
