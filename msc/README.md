# CH32V307 MSC 拖放燒錄 v3 SPEED（USBHS composite MSC+CDC 單線）

v3 三項提速（不改硬體）：USBHS 高速口 composite MSC+CDC 單線（512B packet，FS 口不用）、64KB block erase BE4B（大檔；小檔仍 4KB）、SPI 速度協商 48/24/12/6MHz（v3.3：8/8 JEDEC ID 穩定才採用、燒前再驗、降速重試，6MHz 為 proven 下限）+FASTREAD4B+WIP 20µs 輪詢+FF page 跳過+CRC 查表。64MB 預估 6–7 分鐘（擦除 typ 主導）。v3.5 加 EP1 OUT 8KB SW ring（16×512B，ISR 入 ring 立刻 re-ACK、滿才 NAK），USB 接收與 erase/program 重疊；不用 HW double buffer 的理由見 src/out_ring.h。v3.7 加 CONFIG.INI（verify on/off、spi_speed 上限、offset 燒錄起始位址；存 MCU flash 最後 4KB 頁，CDC c/C 顯示/重置）。v3.11 修 `m` 顯示開機快取 FF：按 `m` 即時重讀 JEDEC（等 WIP、3 次重試、8/8 穩定才採用）並同步 ID/容量，開機也加長上電等待與協商重試。v3.12 修 CRC 重寫表溢位：128 筆 delta 表改 O(1) 線性 delta 累加器（advance 可逆、無限重寫），complete 後 watchdog 不洗版、total time 排除等退出 idle。v3.13 修 64MB CRC mismatch 診斷：逐 sector program 後 readback 比對（RMW 整 block 比對）、rewrite old sector 雙讀防 old_crc 污染 expected、資料錯誤自動降 SPI 速度重試、per-MB expected CRC 定位 first bad MB。測試步驟見 README-TEST.md。以下為 v2.3 基底說明。

以 MSC v1（dry-run 已實機確認：`FLASH.ROM` 11845 bytes 偵測、
size/start_cluster 經 CDC log）為基底，**v2 起真的燒錄**：拖
`Flash.rom` / `Flash.bin` 進虛擬隨身碟，data sector 一到就
邊收邊擦/寫到 SPI Flash（無暫存、無 SD 卡），退出磁碟（或 CDC
按 `f`）時讀回整段比 CRC32，PASS/FAIL 經 CDC log、`STATUS.TXT`
和 LED 回報（藍常亮=PASS、紅閃=FAIL）。

**v2.1 修復（2026-12-17 log 觸發）**：主機可能先建
`FLASH.ROM size=0 start_cluster=0`、寫 data、關檔時才更新
`size=670 start_cluster=7`。v2 會把 0→7 當新複製重啟，
且 cluster 未知期間的 data 只進 4-sector cache 被丟失，
finalize 判 FAIL incomplete（host 模擬已重現：received
0 of 2 sectors）。v2.1：0→valid 不重啟、未知期間 data
進 reorder window 待 flush、foreign sector purge 防誤燒。
詳見 `README-TEST.md`。尚未上實體板驗證。

基底同 v1：官方 startup/linker、USBFS composite（CDC EP1/2/3 +
MSC EP4/5，同一個 FS 口 PA11/PA12）、SPI1 PA4–PA7、Macronix
C2 20 1A 64MB、4-byte opcode（SE4B 0x21 / PP4B 0x12 /
READ4B 0x13）。SPI clock 由 v3 的 ~1.5MHz 提高到 ~6MHz
（BR=011，PCLK2/16）。

本地編譯零 warning（clang/lld，.bin 27036 bytes，text 27020 /
data 2064 / bss 50324），host 端模擬測試全過（見下），
**尚未上實體板驗證**。

## 串流設計

- **對映**：WRITE(10) data sector → cluster → 走 FAT chain 得
  chain index → file offset。NOR page 擦過後可任意順序寫，
  所以 data 亂序到達沒問題；只有「cluster 對映還不知道」
  （FAT/dir 尚未更新）的 sector 進 **16KB reorder window**
  （32 sectors）等，FAT 或 dir 一更新就 flush。Window 滿 →
  CDC 印 ERROR、`STATUS.TXT` 記 ERROR、LED 紅閃（MSC 寫入
  仍照收丟棄，讓主機複製不中斷）。Finalize 時 window 還有
  剩、且 FAT chain 不完整，會警告並假設 cluster 連續配置
  做最後 flush。
- **Erase-on-write**：sector 第一次碰到某 4KB block 時先擦
  （erase bitmap 追蹤，64MB 上限 2KB），並預擦下一個 block
  （erase-ahead，檔案大小已知時）。Erase/program 期間 MSC
  回應會 stall（EP4 NAK），主機 BOT timeout 內完成即可；
  4KB erase 典型數十 ms、page program <1ms。
- **Program**：256B page 逐頁寫，不跨 page 邊界。
- **CRC32**：收到 sector 的 CRC 用 segment-combine 樹累積
  （`crc32_combine` 合併 512B leaf，任意到達順序都正確，
  不需存檔案）。CRC 長度 = 檔案大小進位到 512B（最後 sector
  的 padding 以主機寫入內容計），clamp 到晶片容量；verify
  讀回同一範圍比對。
- **完成觸發**：退出磁碟（START STOP UNIT eject）或 CDC `f`。
  先檢查 coverage（interval 集合必須完整覆蓋檔案 sectors），
  缺 sector → FAIL incomplete；再讀回 CRC 比對。
- **安全**：檔案 > 晶片容量（或 >64MB v2 上限）直接拒絕並
  ERROR；只認根目錄 `FLASH.ROM`/`FLASH.BIN`，系統/隱藏檔
  忽略；複製中取消/拔線 → STATUS 顯示 incomplete FAIL，
  晶片上是部分映像（無暫存的固有取捨）。同一 sector 被
  重寫且內容不同 → block read-modify-write，但串流 CRC
  失效，finalize 判 FAIL（內容相同則忽略）。
- CDC 指令保留：`i` JEDEC、`r` 讀 16B、`m` 狀態、`t`/`T`
  擦寫測試、`f` finalize、`?` 說明。

## 接線（同 v3，斷電接，只接 3.3V Flash）

| Flash 腳位 | 訊號 | 接到 |
|---|---|---|
| 1 | CS# | PA4（絲印 A4） |
| 2 | DO / MISO | PA6（絲印 A6） |
| 3 | WP# | 3.3V |
| 4 | GND | GND |
| 5 | DI / MOSI | PA7（絲印 A7） |
| 6 | CLK | PA5（絲印 A5） |
| 7 | HOLD# | 3.3V |
| 8 | VCC | 板子 3.3V |

## 測試步驟

1. 燒 `build/ch32v307-msc-v21.hex`，插 FS 口（藍燈亮有 COM 那邊）。
2. 先開 COM port（115200），按 `i` 確認 JEDEC C2 20 1A。
   **注意：拖檔會真的擦寫晶片從位址 0 開始的 sector。**
3. 小檔測試：拖一個 `Flash.rom`（例如先前那個 11845 bytes）
   進 **FLASH PROG** 磁碟。預期 COM log 類似：

   ```
   [MSC] streaming program started (erase-on-write)
   [MSC] detected FLASH.ROM size=0 start_cluster=7 start_lba=153 (streaming)
   [MSC] detected FLASH.ROM size=11845 start_cluster=7 start_lba=153 (streaming)
   [MSC] summary FLASH.ROM size=11845 counted=... (streaming)
   ```

4. 用系統「退出」磁碟（或 COM 按 `f`），預期：

   ```
   [MSC] verifying 11845 bytes, CRC32 readback...
   [MSC] CRC expected=XXXXXXXX readback=XXXXXXXX
   [MSC] PASS: programmed + CRC32 verify OK
   [MSC] ejected (START STOP) - replug to remount
   ```

   藍燈常亮。重新插拔後開 `STATUS.TXT` 應顯示 PASS 與 CRC。
   COM 按 `r` 可讀位址 0 前 16 bytes 對照原檔開頭。
5. 大檔測試：拖 1MB 檔，預期時間粗估：USB FS 傳輸約
   1–2 秒（0.5–1 MB/s）+ erase（256 blocks × 數十 ms，
   約 8–16 秒，erase-ahead 會跟傳輸部分重疊 stall）+
   program/verify 數秒。總計約 15–30 秒屬正常，複製進度條
   可能走走停停（erase stall），不要中途拔線。

若 FAIL：把完整 `[MSC]` log 貼回來（FAIL 原因、received
sectors、CRC expected/readback 都有印）。

## Host 模擬測試

`tests/host_test.c`（`cc -DMSC_HOST_TEST tests/host_test.c
src/msc.c -o /tmp/msc_test && /tmp/msc_test`）：BOT/SCSI/FAT
全套 + 模擬 64MB Flash（erase=FF、program=AND）驗證：
3000B 檔 eject PASS、11845B 檔 cluster 亂序到達（先寫第二
cluster、FAT chain 後到走 window）eject PASS 且 Flash 內容
逐 byte 一致、STATUS 顯示 PASS、不完整複製 eject FAIL、670B 檔 dir 先 0/0→data→FAT→
670/cluster7 順序（v2 會 FAIL incomplete）eject PASS、
9000B 非連續 cluster 混入系統 sector 不誤燒 PASS。
本次執行：**ALL PASS**。

## 限制（v2）

- 虛擬碟容量 = 晶片容量 + 4MiB margin（64MiB 晶片 → 68MiB
  磁碟、可用約 67.9MiB），剛好晶片大小的檔案放得下；燒錄
  上限仍是晶片容量，超過直接拒絕。檔案上限 64MB（erase
  bitmap 尺寸）；晶片 >64MB 時 >64MB 的檔案拒絕。
- 燒滿 64MB 很慢：USB 全速 + 逐 sector 擦除 + 校驗粗估
  10–30 分鐘，CDC 每 4MB 印進度；USBHS 提速為後續優化。
- 只燒根目錄 `Flash.rom`/`Flash.bin`，燒到晶片位址 0 起。
  不備份原內容；取消/拔線留部分映像。
- Data sector 若在任何 dir entry 出現前到達，不會被
  buffer。v2.1 起 dir entry 已出現但 start_cluster=0
  （主機關檔時才填 size/cluster，2026-12-17 實機 log
  出現此順序）期間到達的 data sector 會先進 window，
  cluster 一填入就 flush 燒錄；混在其中的系統 sector
  會被 purge，不會被 contiguous fallback 誤燒。
- FS 速度慢，大檔以分鐘計；USBHS MSC 是之後的優化。
- Eject 後重新插拔磁碟才回來；FAT/root 狀態在 RAM，
  重燒/斷電重置（燒錄結果在 SPI Flash 上，不受影響）。

## 檔案

- `src/msc.c` / `src/msc.h`：BOT + SCSI + 虛擬 FAT16 +
  streaming programmer（window/CRC tree/erase bitmap）
- `src/main.c`：CDC 指令、SPI flash callbacks（erase/program/
  read）、LED PASS/FAIL
- `src/usb_desc.c`、`src/ch32v30x_usbfs_device.c`：同 v1
- `tests/host_test.c`：host 模擬測試
- `build/ch32v307-msc-v21.hex` / `.bin`：韌體
