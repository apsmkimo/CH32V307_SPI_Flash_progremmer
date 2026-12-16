# diag10：官方 startup / Link.ld / SystemInit 原樣版 USB CDC echo

## 與 diag1–9 的差異

停止修補自製 startup，改用官方 EVT（openwch/ch32v307）SimulateCDC USBFS 範例的檔案原樣：

- `src/startup_ch32v30x_D8C.S`：官方 `EVT/EXAM/SRC/Startup/startup_ch32v30x_D8C.S`，
  **未修改任何一行**（clang 可直接組譯，無需語法適配）。官方流程：
  gp/sp → .data copy → .bss zero → corecfgr/INTSYSCR/mstatus(0x6088) →
  mtvec → `jal SystemInit` → mepc=main → `mret`。
- `Link.ld`：官方 `EVT/EXAM/SRC/Ld/Link.ld`，僅改 MEMORY 兩行配合晶片
  option byte 配置 256K+64K（官方註解列為支援選項）：
  FLASH 288K→256K、RAM 32K→64K。FLASH ORIGIN 0x00000000（官方原樣）。
  stack 由官方 .stack section 配置在 RAM 頂端 2KB。
- `vendor/src/system_ch32v30x.c` / `vendor/inc/system_ch32v30x.h`：
  範例 User/ 目錄原樣覆蓋。
- USB device 程式碼與 main 沿用 `~/workspace/ch32v307-usb-cdc/` 的 echo 版
  （UART bridge 改 echo、DTR banner、LED 狀態），ISR 屬性為
  `interrupt("machine")`（clang 不支援 WCH-Interrupt-fast，既有適配）。
- Makefile objcopy 加 `-R .stack -R .bss`，避免官方 .stack section
  被寫進 bin/hex（否則 bin 會被 padding 到 RAM 位址）。

編譯：clang/lld，零 warning，.bin 4252 bytes。未實體板驗證。

## LED 意義（PA15 紅 / PB4 藍）

- 紅燈慢閃、藍燈滅：韌體在跑，等待 USB 列舉。
- 藍燈常亮、紅燈滅：已列舉（COM port 出現）。
- 打字時藍燈切換：echo 活動。
- 兩燈全滅：韌體沒進 main。
- 紅藍快閃：本版無 trap 報告 pattern，需回報實際狀態。

## 測試步驟

1. 用成功的方法燒 `build/ch32v307-usb-cdc-diag10.hex`
   （MounRiver，或 LinkUtility 不勾 Erase All、需要時 read-protect lock），拔 Link 按 RST。
2. 先看 LED：紅燈慢閃代表進 main。
3. 兩個 USB-C 口都試（FS PA11/12 與 HS PB6/7 左右未知）：
   插對全速口出現 COM port（VID 0x1A86 / PID 0xFE0C），藍燈常亮。
4. 串口終端開 COM port（baud 任意），應收到 banner，打字 echo 回來。

## 結果判讀

- 出現 COM port + echo 成功：根因在自製 startup/linker，之後韌體全改官方配置。
- 紅燈慢閃但兩個口都沒 COM port：啟動正常，問題在 USB 列舉
  （48MHz 時鐘、HSE 假設、PHY、插口）。
- LED 全滅：連官方 startup 都進不了 main，嫌疑轉向燒錄路徑對
  >4KB 映像的完整性（clone Link + MounRiver + lock）、option byte
  配置與映像不一致、或晶振/電源。
